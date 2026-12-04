#!/usr/bin/env python3
"""Offline verification suite for Monolith adaptive PIE animation observation (no Editor, no PIE, no build).

Covers:
  1. Reversed AnimNodeProperties index math (AllocatedIndex <-> PropertyArrayPos).
  2. Duplicate short node names across nested graphs, StateAlias 1-to-N mapping, & unavailable debug data.
  3. Same-class multi-instance disambiguation (synthetic + optional local saved fixture if present).
  4. Recompile index shift & same-path layout drift -> stale rejection without silently sampling another node.
  5. Optional saved dual-fingerprint regression (identical topology, changed authored params).
  6. Budget planning & pre-flight TCHAR rejection / optional target omission.
  7. In-memory fake MCP live-session cancellation when binding_healthy flips false.
  8. closed=False retries, timeout drain+close, token redaction, single cancel across multi-endpoint stale.
  9. Existing output_dir preservation, extra observation_target_ids rejection, audit-saved tri-state close proof,
     events.jsonl size_limit_marker + boundary audit, and thin CLI `run` smoke test.
 10. Static C++ safety, cache-contract, and MonolithPIE boundary-hook audit.
"""
from __future__ import annotations

import importlib.util
import io
import json
import re
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from typing import Any, Dict, List
from unittest import mock

MONOLITH_ROOT = Path(__file__).resolve().parents[2]
HELPER_PATH = MONOLITH_ROOT / "Skills/monolith-pie-testing/scripts/pie_adaptive_anim.py"
SPEC = importlib.util.spec_from_file_location("pie_adaptive_anim", HELPER_PATH)
assert SPEC and SPEC.loader
helper = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(helper)

ANIM_PRIVATE = MONOLITH_ROOT / "Source/MonolithAnimation/Private"
PIE_ACTIONS_CPP = MONOLITH_ROOT / "Source/MonolithPIE/Private/MonolithPIEActions.cpp"

# Optional external real-world saved fixtures (tests skip cleanly when absent on other machines).
OPT_ARC_8BCC_FRAMES = Path("F:/Work/ArcRaidersReverse/Saved/Monolith/PIE/8BCC74DD477524177B446383EA6BC1D1/frames.jsonl")
OPT_AUDIT_SNAPSHOTS = Path("F:/Work/ArcRaidersReverse/Saved/CodexRuns/F_PIE_CrossProjectAudit_20261203/AnimBPAdaptability/evidence-snapshots")


class TestMonolithPIEAdaptiveAnimOffline(unittest.TestCase):
    def test_01_reversed_anim_node_property_index_domain(self) -> None:
        self.assertEqual(helper.allocated_index_to_property_array_pos(0, 120), 119)
        self.assertEqual(helper.allocated_index_to_property_array_pos(109, 120), 10)
        self.assertEqual(helper.allocated_index_to_property_array_pos(120, 120), -1)
        self.assertEqual(helper.allocated_index_to_property_array_pos(-1, 120), -1)
        self.assertEqual(helper.property_array_pos_to_allocated_index(10, 120), 109)

    def test_02_recompile_index_shift_and_alias_1_to_n(self) -> None:
        guid_pivot = "11111111-2222-3333-4444-555555555555"
        guid_alias_trans = "AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"

        mapping_v1 = {
            "debug_mapping_status": "available",
            "compile_generation": 1,
            "compiled_layout_fingerprint": "layout_v1",
            "nodes": [
                {
                    "source": {
                        "graph_path": "/Game/Test/ABP_Loco:Move_SM.PivotFwdToBwd",
                        "node_guid": guid_pivot,
                        "node_name": "AnimGraphNode_SequencePlayer_0",
                    },
                    "mapping_status": "unique",
                    "compiled_bindings": [
                        {
                            "allocated_node_index": 40,
                            "property_array_pos": 59,
                            "node_property": "AnimGraphNode_SequencePlayer_25",
                        }
                    ],
                },
                {
                    "source": {
                        "graph_path": "/Game/Test/ABP_Loco:Move_SM.PivotBwdToFwd",
                        "node_guid": "99999999-2222-3333-4444-555555555555",
                        "node_name": "AnimGraphNode_SequencePlayer_0",
                    },
                    "mapping_status": "unique",
                    "compiled_bindings": [
                        {
                            "allocated_node_index": 41,
                            "property_array_pos": 58,
                            "node_property": "AnimGraphNode_SequencePlayer_26",
                        }
                    ],
                },
            ],
            "state_machines": [
                {
                    "machine_name": "Test_SM",
                    "transitions": [
                        {
                            "transition_guid": guid_alias_trans,
                            "is_alias_expanded": True,
                            "mapping_status": "multiple",
                            "baked_transitions": [
                                {"baked_transition_index": 4, "exit_rules": [{"node_property": "AnimGraphNode_TransitionResult_6"}]},
                                {"baked_transition_index": 9, "exit_rules": [{"node_property": "AnimGraphNode_TransitionResult_11"}]},
                            ],
                        }
                    ],
                }
            ],
        }

        mapping_v2 = {
            **mapping_v1,
            "compile_generation": 2,
            "compiled_layout_fingerprint": "layout_v2",
            "nodes": [
                {
                    "source": {
                        "graph_path": "/Game/Test/ABP_Loco:Move_SM.PivotFwdToBwd",
                        "node_guid": guid_pivot,
                        "node_name": "AnimGraphNode_SequencePlayer_0",
                    },
                    "mapping_status": "unique",
                    "compiled_bindings": [
                        {
                            "allocated_node_index": 41,
                            "property_array_pos": 59,
                            "node_property": "AnimGraphNode_SequencePlayer_26",
                        }
                    ],
                }
            ],
        }

        r1 = helper.resolve_node_guid_in_mapping(mapping_v1, guid_pivot)
        r2 = helper.resolve_node_guid_in_mapping(mapping_v2, guid_pivot)
        self.assertEqual(r1["bindings"][0]["node_property"], "AnimGraphNode_SequencePlayer_25")
        self.assertEqual(r2["bindings"][0]["node_property"], "AnimGraphNode_SequencePlayer_26")

        alias_res = helper.resolve_transition_guid_in_mapping(mapping_v1, guid_alias_trans)
        self.assertEqual(alias_res["status"], "multiple")
        self.assertEqual(alias_res["delegate_properties"], ["AnimGraphNode_TransitionResult_6", "AnimGraphNode_TransitionResult_11"])

        unavail = helper.resolve_node_guid_in_mapping({"debug_mapping_status": "unavailable", "nodes": []}, guid_pivot)
        self.assertEqual(unavail["status"], "unavailable")

        stale = helper.evaluate_binding_staleness(
            expected_class_layout_fingerprint="layout_v1",
            actual_class_layout_fingerprint="layout_v2",
            expected_compile_generation=1,
            actual_compile_generation=2,
        )
        self.assertTrue(stale["stale"])
        self.assertIn("class_layout_fingerprint_changed", stale["reasons"])
        self.assertIn("compile_generation_changed", stale["reasons"])

    def test_03_duplicate_class_disambiguation_synthetic_and_optional_fixture(self) -> None:
        # Synthetic 4-instance inventory (always runs on every machine)
        syn_inv = [
            {
                "role": "main",
                "instance_path": "/Game/Test:Mesh.ABP_Main_C_0",
                "instance_unique_id": 100,
                "class_path": "/Game/Test/ABP_Main.ABP_Main_C",
                "compile_generation": 1,
                "compiled_layout_fingerprint": "fp_main",
                "instance_ordinal_within_class": 0,
            },
            {
                "role": "linked",
                "instance_path": "/Game/Test:Mesh.ABP_Dup_C_0",
                "instance_unique_id": 101,
                "class_path": "/Game/Test/ABP_Dup.ABP_Dup_C",
                "compile_generation": 1,
                "compiled_layout_fingerprint": "fp_dup",
                "instance_ordinal_within_class": 0,
                "parent_node_property": "AnimGraphNode_LinkedAnimLayer_0",
            },
            {
                "role": "linked",
                "instance_path": "/Game/Test:Mesh.ABP_Dup_C_1",
                "instance_unique_id": 102,
                "class_path": "/Game/Test/ABP_Dup.ABP_Dup_C",
                "compile_generation": 1,
                "compiled_layout_fingerprint": "fp_dup",
                "instance_ordinal_within_class": 1,
                "parent_node_property": "AnimGraphNode_LinkedAnimLayer_1",
            },
            {
                "role": "postprocess",
                "instance_path": "/Game/Test:Mesh.ABP_Post_C_0",
                "instance_unique_id": 103,
                "class_path": "/Game/Test/ABP_Post.ABP_Post_C",
                "compile_generation": 1,
                "compiled_layout_fingerprint": "fp_post",
                "instance_ordinal_within_class": 0,
            },
        ]
        dup_syn = helper.match_instance_selector(syn_inv, {"class_path": "/Game/Test/ABP_Dup.ABP_Dup_C"})
        self.assertEqual(dup_syn["status"], "ambiguous")
        self.assertEqual(len(dup_syn["candidates"]), 2)

        exact_syn = helper.match_instance_selector(
            syn_inv,
            {"class_path": "/Game/Test/ABP_Dup.ABP_Dup_C", "parent_node_property": "AnimGraphNode_LinkedAnimLayer_1"},
        )
        self.assertEqual(exact_syn["status"], "unique")
        self.assertEqual(exact_syn["matched_index"], 2)

        # Optional 30-instance real saved fixture check when present locally
        if OPT_ARC_8BCC_FRAMES.exists():
            f0 = json.loads(OPT_ARC_8BCC_FRAMES.read_text(encoding="utf-8").splitlines()[0])
            anim_data = next(p["data"] for p in f0["endpoints"][0]["providers"] if p["provider"] == "runtime_animation")
            mesh = anim_data["meshes"][0]
            raw_insts = mesh["instances"]
            self.assertEqual(len(raw_insts), 30)

            ordinals: Dict[str, int] = {}
            inventory: List[Dict[str, Any]] = []
            for idx, inst in enumerate(raw_insts):
                cls = inst["class_path"]
                ord_idx = ordinals.get(cls, 0)
                ordinals[cls] = ord_idx + 1
                role = "main" if idx == 0 else ("postprocess" if idx == len(raw_insts) - 1 else "linked")
                inventory.append(
                    {
                        "role": role,
                        "instance_path": inst["instance_path"],
                        "instance_unique_id": 1000 + idx,
                        "class_path": cls,
                        "compile_generation": 1,
                        "compiled_layout_fingerprint": f"fp_{cls.split('.')[-1]}",
                        "instance_ordinal_within_class": ord_idx,
                        "parent_node_property": f"AnimGraphNode_LinkedAnimLayer_{idx}" if role == "linked" else "",
                    }
                )

            dup_cls = next(cls for cls, cnt in ordinals.items() if cnt > 1)
            dup_match = helper.match_instance_selector(inventory, {"class_path": dup_cls})
            self.assertEqual(dup_match["status"], "ambiguous")

            inv_mesh = {
                "component_name": "CharacterMesh0",
                "component_path": mesh["component_path"],
                "attachment_epoch": 1,
                "instances": inventory,
            }
            rej_plan = helper.compile_budgeted_sampling_plan(
                inv_mesh,
                {},
                [{"alias": "dup_ambig", "class_path": dup_cls, "required": True}],
            )
            self.assertFalse(rej_plan["admitted"])
            self.assertEqual(rej_plan["rejections"][0]["reason"], "ambiguous")

    def test_04_dual_fingerprint_catches_param_change_with_same_topology(self) -> None:
        base_graph = {
            "/Game/Test/ABP_Sample:AnimGraph": {
                "graph_type": "AnimationGraph",
                "nodes": [
                    {
                        "node_guid": "11111111-1111-1111-1111-111111111111",
                        "class": "AnimGraphNode_SequencePlayer",
                        "pins": [
                            {"name": "PlayRate", "direction": "EGPD_Input", "connected_to": [], "default_value": "1.0"}
                        ],
                    }
                ],
            }
        }
        edited_graph = {
            "/Game/Test/ABP_Sample:AnimGraph": {
                "graph_type": "AnimationGraph",
                "nodes": [
                    {
                        "node_guid": "11111111-1111-1111-1111-111111111111",
                        "class": "AnimGraphNode_SequencePlayer",
                        "pins": [
                            {"name": "PlayRate", "direction": "EGPD_Input", "connected_to": [], "default_value": "1.5"}
                        ],
                    }
                ],
            }
        }
        fp_a = helper.compute_source_fingerprints_from_graphs(base_graph, {"edge": {"crossfade": 0.2}})
        fp_b = helper.compute_source_fingerprints_from_graphs(edited_graph, {"edge": {"crossfade": 0.415}})
        self.assertEqual(fp_a["source_topology"], fp_b["source_topology"])
        self.assertNotEqual(fp_a["authored_params_and_bindings"], fp_b["authored_params_and_bindings"])

        # Optional real saved snapshots check when present locally
        r02_p = OPT_AUDIT_SNAPSHOTS / "R02_before.graphs.full.json"
        r03_p = OPT_AUDIT_SNAPSHOTS / "R03_after.graphs.full.json"
        r04_p = OPT_AUDIT_SNAPSHOTS / "R04_before.properties.json"
        r05_p = OPT_AUDIT_SNAPSHOTS / "R05_after.properties.json"
        if r02_p.exists() and r03_p.exists() and r04_p.exists() and r05_p.exists():
            r02 = json.loads(r02_p.read_text(encoding="utf-8"))
            r03 = json.loads(r03_p.read_text(encoding="utf-8"))
            r04 = json.loads(r04_p.read_text(encoding="utf-8"))
            r05 = json.loads(r05_p.read_text(encoding="utf-8"))
            fp_before = helper.compute_source_fingerprints_from_graphs(r02, {"edge2": r04.get("edge2")})
            fp_after = helper.compute_source_fingerprints_from_graphs(r03, {"edge2": r05.get("edge2")})
            self.assertEqual(fp_before["source_topology"], fp_after["source_topology"])
            self.assertNotEqual(fp_before["authored_params_and_bindings"], fp_after["authored_params_and_bindings"])

    def test_05_budget_rejection_and_optional_omission(self) -> None:
        inv_mesh = {
            "component_name": "CharacterMesh0",
            "component_path": "/Game/Levels/Test:Pawn.CharacterMesh0",
            "attachment_epoch": 1,
            "instances": [
                {
                    "role": "main",
                    "instance_path": "/Game/Levels/Test:Pawn.ABP_A_C_0",
                    "instance_unique_id": 1,
                    "class_path": "/Game/Test/ABP_A.ABP_A_C",
                    "compile_generation": 1,
                    "compiled_layout_fingerprint": "fp_a",
                    "instance_ordinal_within_class": 0,
                },
                {
                    "role": "linked",
                    "instance_path": "/Game/Levels/Test:Pawn.ABP_B_C_0",
                    "instance_unique_id": 2,
                    "class_path": "/Game/Test/ABP_B.ABP_B_C",
                    "compile_generation": 1,
                    "compiled_layout_fingerprint": "fp_b",
                    "instance_ordinal_within_class": 0,
                    "parent_node_property": "AnimGraphNode_LinkedAnimLayer_0",
                },
            ],
        }
        plan_opt = helper.compile_budgeted_sampling_plan(
            inv_mesh,
            {},
            [
                {"alias": "a", "role": "main", "state_machines": ["SM1"], "include_active_players": False, "required": True},
                {"alias": "b", "role": "linked", "state_machines": ["SM2", "SM3", "SM4", "SM5"], "include_active_players": True, "max_active_players": 10, "required": False},
            ],
            max_output_chars=2400,
        )
        self.assertTrue(plan_opt["admitted"])
        self.assertEqual(plan_opt["schema"], helper.SAMPLING_PLAN_SCHEMA)
        self.assertEqual(len(plan_opt["omissions"]), 1)
        self.assertEqual(plan_opt["omissions"][0]["alias"], "b")

        plan_req = helper.compile_budgeted_sampling_plan(
            inv_mesh,
            {},
            [
                {"alias": "a", "role": "main", "state_machines": ["SM1", "SM2", "SM3", "SM4"], "variables": [f"V{i}" for i in range(20)], "required": True},
            ],
            max_output_chars=1500,
        )
        self.assertFalse(plan_req["admitted"])
        self.assertEqual(plan_req["rejections"][0]["reason"], "required_target_exceeds_frame_tchar_budget")

    def _make_base_fake_client(self, project_path: Path):
        class BaseFakeClient:
            def __init__(self) -> None:
                self.calls: List[str] = []
                self.open_params_seen: List[Dict[str, Any]] = []
                self.cancel_count = 0
                self.close_count = 0
                self.poll_count = 0

            def pie(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                self.calls.append(f"pie.{action}")
                if action == "capabilities":
                    return {
                        "schema": "monolith.pie.capabilities.v1",
                        "project_file": str(project_path),
                        "providers": [{"name": helper.PROVIDER_NAME, "schema": helper.PROVIDER_SCHEMA}],
                    }
                if action == "list_targets":
                    return {
                        "targets": [
                            {
                                "target_id": "T1",
                                "world_path": "/Game/Levels/UEDPIE_1_Test.Test",
                                "pawn_path": "/Game/Levels/UEDPIE_1_Test.Test:PersistentLevel.Pawn_0",
                            }
                        ]
                    }
                if action == "open_session":
                    self.open_params_seen.append(dict(params or {}))
                    return {"session_id": "S1", "control_token": "SECRET_TOKEN_DO_NOT_WRITE", "status": "ready"}
                if action == "run_steps":
                    return {"session_id": "S1", "status": "running"}
                if action == "cancel_session":
                    self.cancel_count += 1
                    return {"session_id": "S1", "status": "cancelled", "cleanup": [{"key": "W", "status": "release_submitted_not_consumption_proven"}]}
                if action == "close_session":
                    self.close_count += 1
                    return {"session_id": "S1", "closed": True}
                raise AssertionError(f"unexpected pie action {action}")

            def animation(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                self.calls.append(f"animation.{action}")
                if action == "build_pie_sampling_plan":
                    return {
                        "admitted": True,
                        "manifest_id": "M1",
                        "attachment_signature": "SIG1",
                        "attachment_epoch": 1,
                        "budget_report": {"provider_options_tchars": 400, "estimated_frame_provider_tchars": 1200},
                        "structure_manifests_by_class": {"/Game/Test/ABP.ABP_C": {"nodes": []}},
                        "pie_open_session_fragment": {
                            "providers": [helper.PROVIDER_NAME],
                            "provider_options": {helper.PROVIDER_NAME: {"manifest_id": "M1", "instances": [{"alias": "loco", "role": "main"}]}},
                        },
                        "rejections": [],
                        "omissions": [],
                    }
                raise AssertionError(f"unexpected animation action {action}")

        return BaseFakeClient

    def test_06_fake_mcp_cancels_cleanly_on_uncompiled_rebind_staleness(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp) / "Fixture.uproject"
            Base = self._make_base_fake_client(proj)

            class StaleClient(Base):
                def pie(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                    if action == "poll_session":
                        self.calls.append("pie.poll_session")
                        self.poll_count += 1
                        if self.poll_count == 1:
                            return {
                                "status": "running",
                                "stop_reason": "",
                                "next_sequence": 2,
                                "ring_gap": False,
                                "has_more": False,
                                "writer_finished": False,
                                "writer_dropped_records": 0,
                                "writer_error": "",
                                "records": [
                                    {
                                        "kind": "frame",
                                        "endpoints": [
                                            {
                                                "providers": [
                                                    {
                                                        "provider": helper.PROVIDER_NAME,
                                                        "data": {
                                                            "binding_healthy": False,
                                                            "boundary_events": [{"kind": "attachment_changed", "detail": "linked layer rebound"}],
                                                            "instances": {"loco": {"status": "stale_binding", "stale_reason": "attachment_signature_changed"}},
                                                        },
                                                    }
                                                ]
                                            }
                                        ],
                                    }
                                ],
                            }
                        return {
                            "status": "cancelled",
                            "stop_reason": "owner_cancelled",
                            "next_sequence": 3,
                            "ring_gap": False,
                            "has_more": False,
                            "writer_finished": True,
                            "writer_dropped_records": 0,
                            "writer_error": "",
                            "cleanup": [{"key": "W", "status": "release_submitted_not_consumption_proven"}],
                            "records": [],
                        }
                    return super().pie(action, params)

            fake = StaleClient()
            summary = helper.run_adaptive_managed_session(
                fake,  # type: ignore[arg-type]
                expected_project=str(proj),
                target_id="T1",
                component_name="CharacterMesh0",
                plan_request={"targets": [{"alias": "loco", "role": "main"}]},
                scenario={"schema": "monolith.pie.scenario.v1", "steps": [{"op": "key_down", "key": "W"}, {"op": "wait", "game_seconds": 1.0}, {"op": "key_up", "key": "W"}]},
                output_dir=Path(tmp) / "run1",
                mode="control",
                poll_sleep_seconds=0.0,
            )
            self.assertTrue(summary["stale_triggered_cancel"])
            self.assertEqual(fake.cancel_count, 1)
            self.assertEqual(summary["execution_status"]["status"], "cancelled")
            self.assertEqual(summary["evidence_status"]["status"], "incomplete_or_stale")
            self.assertEqual(summary["evidence_status"]["stale_frame_indices"], [0])
            self.assertEqual(summary["cleanup_status"]["status"], "confirmed_closed")
            self.assertTrue((Path(tmp) / "run1" / "structure_manifest.json").exists())

    def test_08_closed_false_retries_and_succeeds_without_cancel(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp) / "Fixture.uproject"
            Base = self._make_base_fake_client(proj)

            class RetryCloseClient(Base):
                def pie(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                    if action == "poll_session":
                        self.calls.append("pie.poll_session")
                        self.poll_count += 1
                        return {
                            "status": "complete",
                            "stop_reason": "observation_duration_elapsed",
                            "next_sequence": 2,
                            "ring_gap": False,
                            "has_more": False,
                            "writer_finished": True,
                            "writer_dropped_records": 0,
                            "writer_error": "",
                            "cleanup": [],
                            "records": [
                                {
                                    "kind": "frame",
                                    "endpoints": [{"providers": [{"provider": helper.PROVIDER_NAME, "data": {"binding_healthy": True}}]}],
                                }
                            ]
                            if self.poll_count == 1
                            else [],
                        }
                    if action == "close_session":
                        self.calls.append("pie.close_session")
                        self.close_count += 1
                        return {"session_id": "S1", "closed": self.close_count >= 2}
                    return super().pie(action, params)

            fake = RetryCloseClient()
            res = helper.run_adaptive_managed_session(
                fake,  # type: ignore[arg-type]
                expected_project=str(proj),
                target_id="T1",
                component_name="CharacterMesh0",
                plan_request={"targets": [{"alias": "loco", "role": "main"}]},
                scenario=None,
                output_dir=Path(tmp) / "retry_close",
                mode="observe",
                observe_game_seconds=0.5,
                poll_sleep_seconds=0.0,
            )
            self.assertEqual(fake.cancel_count, 0)
            self.assertEqual(fake.close_count, 2)
            self.assertEqual(res["execution_status"]["status"], "complete")
            self.assertEqual(res["evidence_status"]["status"], "complete")
            self.assertEqual(res["cleanup_status"]["status"], "confirmed_closed")
            self.assertEqual(fake.open_params_seen[0]["observe_game_seconds"], 0.5)

    def test_09_timeout_cancels_once_drains_final_poll_and_never_leaks_token(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp) / "Fixture.uproject"
            Base = self._make_base_fake_client(proj)

            class TimeoutDrainClient(Base):
                def pie(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                    if action == "poll_session":
                        self.calls.append("pie.poll_session")
                        self.poll_count += 1
                        if self.cancel_count == 0:
                            return {
                                "status": "running",
                                "stop_reason": "",
                                "next_sequence": 1,
                                "ring_gap": False,
                                "has_more": False,
                                "writer_finished": False,
                                "writer_dropped_records": 0,
                                "writer_error": "",
                                "records": [],
                            }
                        if self.poll_count == 1:
                            return {
                                "status": "cancelled",
                                "stop_reason": "owner_cancelled",
                                "next_sequence": 2,
                                "ring_gap": False,
                                "has_more": True,
                                "writer_finished": False,
                                "writer_dropped_records": 1,
                                "writer_error": "disk_warn",
                                "cleanup": [{"key": "W", "status": "release_submitted_not_consumption_proven"}],
                                "records": [{"kind": "frame", "endpoints": [{"providers": [{"provider": helper.PROVIDER_NAME, "data": {"binding_healthy": True}}]}]}],
                            }
                        return {
                            "status": "cancelled",
                            "stop_reason": "owner_cancelled",
                            "next_sequence": 3,
                            "ring_gap": False,
                            "has_more": False,
                            "writer_finished": True,
                            "writer_dropped_records": 1,
                            "writer_error": "disk_warn",
                            "cleanup": [{"key": "W", "status": "release_submitted_not_consumption_proven"}],
                            "records": [],
                        }
                    if action == "close_session":
                        self.calls.append("pie.close_session")
                        self.close_count += 1
                        return {"session_id": "S1", "closed": self.close_count >= 2}
                    return super().pie(action, params)

            fake = TimeoutDrainClient()
            out_dir = Path(tmp) / "timeout_drain"
            res = helper.run_adaptive_managed_session(
                fake,  # type: ignore[arg-type]
                expected_project=str(proj),
                target_id="T1",
                component_name="CharacterMesh0",
                plan_request={"targets": [{"alias": "loco", "role": "main"}]},
                scenario={"schema": "monolith.pie.scenario.v1", "steps": [{"op": "key_down", "key": "W"}]},
                output_dir=out_dir,
                mode="control",
                timeout_seconds=0.0,
                cleanup_timeout_seconds=2.0,
                poll_sleep_seconds=0.0,
            )
            self.assertEqual(fake.cancel_count, 1)
            self.assertGreaterEqual(fake.poll_count, 2)
            self.assertEqual(fake.close_count, 2)
            self.assertTrue(res["execution_status"]["client_wall_timeout"])
            self.assertEqual(res["execution_status"]["status"], "cancelled")
            self.assertEqual(res["evidence_status"]["frame_count"], 1)
            self.assertEqual(res["evidence_status"]["writer_dropped_records"], 1)
            self.assertEqual(res["evidence_status"]["writer_error"], "disk_warn")
            self.assertEqual(res["evidence_status"]["writer_finished"], True)
            self.assertEqual(len(res["cleanup_status"]["cleanup_entries"]), 1)
            self.assertEqual(res["cleanup_status"]["status"], "unconfirmed_or_error")
            self.assertEqual(res["cleanup_status"]["closed"], True)

            for artifact in out_dir.iterdir():
                self.assertNotIn("SECRET_TOKEN_DO_NOT_WRITE", artifact.read_text(encoding="utf-8"))

    def test_10_multi_endpoint_stale_frame_sends_cancel_at_most_once(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp) / "Fixture.uproject"
            Base = self._make_base_fake_client(proj)

            class MultiEndpointStaleClient(Base):
                def pie(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                    if action == "poll_session":
                        self.calls.append("pie.poll_session")
                        self.poll_count += 1
                        if self.poll_count == 1:
                            stale_ep = {
                                "providers": [
                                    {
                                        "provider": helper.PROVIDER_NAME,
                                        "data": {"binding_healthy": False, "boundary_events": [{"kind": "attachment_changed"}]},
                                    }
                                ]
                            }
                            return {
                                "status": "running",
                                "stop_reason": "",
                                "next_sequence": 3,
                                "ring_gap": False,
                                "has_more": False,
                                "writer_finished": False,
                                "writer_dropped_records": 0,
                                "writer_error": "",
                                "records": [
                                    {"kind": "frame", "endpoints": [stale_ep, stale_ep]},
                                    {"kind": "frame", "endpoints": [stale_ep]},
                                ],
                            }
                        return {
                            "status": "cancelled",
                            "stop_reason": "owner_cancelled",
                            "next_sequence": 4,
                            "ring_gap": False,
                            "has_more": False,
                            "writer_finished": True,
                            "writer_dropped_records": 0,
                            "writer_error": "",
                            "cleanup": [],
                            "records": [],
                        }
                    return super().pie(action, params)

            fake = MultiEndpointStaleClient()
            res = helper.run_adaptive_managed_session(
                fake,  # type: ignore[arg-type]
                expected_project=str(proj),
                target_id="T1",
                component_name="CharacterMesh0",
                plan_request={"targets": [{"alias": "loco", "role": "main"}]},
                scenario=None,
                output_dir=Path(tmp) / "multi_stale",
                mode="observe",
                poll_sleep_seconds=0.0,
            )
            self.assertEqual(fake.cancel_count, 1)
            self.assertEqual(res["evidence_status"]["stale_frame_indices"], [0, 1])
            self.assertEqual(res["cleanup_status"]["status"], "confirmed_closed")

    def test_11_existing_output_dir_not_overwritten_and_extra_observe_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp) / "Fixture.uproject"
            Base = self._make_base_fake_client(proj)

            class RejectPlanClient(Base):
                def animation(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                    self.calls.append(f"animation.{action}")
                    return {
                        "admitted": False,
                        "manifest_id": "M_REJ",
                        "attachment_signature": "SIG1",
                        "attachment_epoch": 1,
                        "budget_report": {},
                        "structure_manifests_by_class": {},
                        "rejections": [{"reason": "ambiguous"}],
                        "omissions": [],
                    }

            fake = RejectPlanClient()
            out_dir = Path(tmp) / "preserved"
            first = helper.run_adaptive_managed_session(
                fake,  # type: ignore[arg-type]
                expected_project=str(proj),
                target_id="T1",
                component_name="CharacterMesh0",
                plan_request={"targets": [{"alias": "x", "role": "main"}]},
                scenario=None,
                output_dir=out_dir,
                mode="observe",
            )
            self.assertFalse(first["admitted"])
            orig_manifest = (out_dir / "structure_manifest.json").read_text(encoding="utf-8")

            with self.assertRaises(FileExistsError):
                helper.run_adaptive_managed_session(
                    fake,  # type: ignore[arg-type]
                    expected_project=str(proj),
                    target_id="T1",
                    component_name="CharacterMesh0",
                    plan_request={"targets": [{"alias": "x", "role": "main"}]},
                    scenario=None,
                    output_dir=out_dir,
                    mode="observe",
                )
            self.assertEqual((out_dir / "structure_manifest.json").read_text(encoding="utf-8"), orig_manifest)

            fresh_fake = Base()
            with self.assertRaises(ValueError):
                helper.run_adaptive_managed_session(
                    fresh_fake,  # type: ignore[arg-type]
                    expected_project=str(proj),
                    target_id="T1",
                    component_name="CharacterMesh0",
                    plan_request={"targets": [{"alias": "x", "role": "main"}]},
                    scenario=None,
                    output_dir=Path(tmp) / "extra_cli",
                    mode="observe",
                    observe_target_ids=["T2_AUTH"],
                )
            with self.assertRaises(ValueError):
                helper.run_adaptive_managed_session(
                    fresh_fake,  # type: ignore[arg-type]
                    expected_project=str(proj),
                    target_id="T1",
                    component_name="CharacterMesh0",
                    plan_request={"targets": [{"alias": "x", "role": "main"}]},
                    scenario=None,
                    output_dir=Path(tmp) / "extra_profile",
                    mode="observe",
                    profile_open_session={"observation_target_ids": ["T2_AUTH"]},
                )
            self.assertEqual(fresh_fake.calls, [])

    def test_12_audit_saved_close_unverified_events_and_cli_run_subcommand(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            proj = td / "Fixture.uproject"
            frames_p = td / "frames.jsonl"
            summary_p = td / "summary.json"
            events_p = td / "events.jsonl"
            client_p = td / "client_session.jsonl"
            frames_p.write_text(
                json.dumps({"kind": "frame", "endpoints": [{"providers": [{"provider": helper.PROVIDER_NAME, "data": {"binding_healthy": True}}]}]}) + "\n",
                encoding="utf-8",
            )
            summary_p.write_text(
                json.dumps({"status": "complete", "stop_reason": "observation_duration_elapsed", "writer_finished": True, "writer_dropped_records": 0, "writer_error": ""}),
                encoding="utf-8",
            )
            events_p.write_text(
                json.dumps({"kind": "size_limit_marker", "attempted_kind": "frame", "measured_tchars": 70000, "limit_tchars": 65536}) + "\n",
                encoding="utf-8",
            )

            no_close_audit = helper.audit_saved_files(frames_p, summary_p)
            self.assertIsNone(no_close_audit["cleanup_status"]["closed"])
            self.assertEqual(no_close_audit["cleanup_status"]["writer_finished"], True)
            self.assertEqual(no_close_audit["cleanup_status"]["status"], "unknown_close_unverified")

            events_audit = helper.audit_saved_files(frames_p, summary_p, events_path=events_p)
            self.assertEqual(events_audit["evidence_status"]["status"], "incomplete_or_stale")
            self.assertEqual(len(events_audit["evidence_status"]["size_limit_markers"]), 1)

            client_p.write_text(
                json.dumps({"action": "close_session", "result": {"closed": True}}) + "\n",
                encoding="utf-8",
            )
            with_close_audit = helper.audit_saved_files(frames_p, summary_p, client_p)
            self.assertEqual(with_close_audit["cleanup_status"]["closed"], True)
            self.assertEqual(with_close_audit["cleanup_status"]["status"], "confirmed_closed")

            plan_req_p = td / "plan_req.json"
            plan_req_p.write_text(json.dumps({"targets": [{"alias": "loco", "role": "main"}]}), encoding="utf-8")
            out_dir = td / "cli_run_out"
            Base = self._make_base_fake_client(proj)

            class CliFakeClient(Base):
                def initialize(self) -> None:
                    self.calls.append("initialize")

                def pie(self, action: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
                    if action == "poll_session":
                        self.calls.append("pie.poll_session")
                        return {
                            "status": "complete",
                            "stop_reason": "observation_duration_elapsed",
                            "next_sequence": 2,
                            "ring_gap": False,
                            "has_more": False,
                            "writer_finished": True,
                            "writer_dropped_records": 0,
                            "writer_error": "",
                            "cleanup": [],
                            "records": [{"kind": "frame", "endpoints": [{"providers": [{"provider": helper.PROVIDER_NAME, "data": {"binding_healthy": True}}]}]}],
                        }
                    return super().pie(action, params)

            fake_cli = CliFakeClient()
            buf = io.StringIO()
            with mock.patch.object(helper, "MonolithMcpClient", return_value=fake_cli), redirect_stdout(buf):
                rc = helper.main(
                    [
                        "run",
                        "--url",
                        "http://127.0.0.1:9316/mcp",
                        "--expected-project",
                        str(proj),
                        "--target",
                        "T1",
                        "--component",
                        "CharacterMesh0",
                        "--plan-request",
                        str(plan_req_p),
                        "--output-dir",
                        str(out_dir),
                        "--mode",
                        "observe",
                        "--observe-seconds",
                        "1.5",
                        "--sample-interval",
                        "0.05",
                    ]
                )
            self.assertEqual(rc, 0)
            payload = json.loads(buf.getvalue())
            self.assertEqual(payload["cleanup_status"]["status"], "confirmed_closed")
            self.assertEqual(fake_cli.open_params_seen[0]["observe_game_seconds"], 1.5)
            self.assertEqual(fake_cli.open_params_seen[0]["sample_interval_seconds"], 0.05)
            self.assertTrue((out_dir / "structure_manifest.json").exists())
            self.assertTrue((out_dir / "summary_4d.json").exists())

    def test_07_static_cpp_safety_cache_and_monolith_pie_hooks(self) -> None:
        adaptive_files = [
            ANIM_PRIVATE / "MonolithAnimAdaptiveTypes.h",
            ANIM_PRIVATE / "MonolithAnimBindingTracker.h",
            ANIM_PRIVATE / "MonolithAnimBindingTracker.cpp",
            ANIM_PRIVATE / "MonolithAnimCompiledMapping.h",
            ANIM_PRIVATE / "MonolithAnimCompiledMapping.cpp",
            ANIM_PRIVATE / "MonolithPIEAdaptiveAnimationProvider.h",
            ANIM_PRIVATE / "MonolithPIEAdaptiveAnimationProvider.cpp",
            ANIM_PRIVATE / "MonolithAnimAdaptiveActions.h",
            ANIM_PRIVATE / "MonolithAnimAdaptiveActions.cpp",
            ANIM_PRIVATE / "Tests/MonolithAnimAdaptiveTests.cpp",
        ]
        for path in adaptive_files:
            self.assertTrue(path.exists(), f"missing migrated file: {path}")

        forbidden_patterns = [
            (r"\bEvaluateAnimation\b|\bEvaluate_AnyThread\b|\bUpdateAnimation\b|\bTickAnimation\b|\bRefreshBoneTransforms\b", "must not force anim graph evaluation"),
            (r"\bCompileBlueprint\b|\bMarkPackageDirty\b|\bSavePackage\b", "must be strictly read-only"),
            (r"\bABP_QD_LocomotionLayer\b|\bABP_LocoLayer\b|\bABP_Snaphook\b|\bCachedQDOutput\b|\bARCAnim", "must not hardcode project-specific or ARC names"),
            (r"\bFEditorDelegates::BeginPIE\b|\bRequestEndPlayMap\b", "must not start/stop PIE"),
            (r"\bActiveCompilingBlueprints\b", "must not use latching compile set"),
        ]

        for path in adaptive_files:
            text = path.read_text(encoding="utf-8")
            self.assertEqual(text.count("{"), text.count("}"), f"unbalanced braces in {path.name}")
            for pat, reason in forbidden_patterns:
                self.assertIsNone(re.search(pat, text), f"{path.name}: {reason}")

        # Verify change-driven caching contract exists in tracker and mapping
        tracker_cpp = (ANIM_PRIVATE / "MonolithAnimBindingTracker.cpp").read_text(encoding="utf-8")
        mapping_cpp = (ANIM_PRIVATE / "MonolithAnimCompiledMapping.cpp").read_text(encoding="utf-8")
        self.assertIn("TryReuseMeshAttachmentCache", tracker_cpp)
        self.assertIn("CommitMeshAttachment", tracker_cpp)
        self.assertIn("bLayoutDirty", tracker_cpp)
        self.assertIn("TryReuseMeshAttachmentCache", mapping_cpp)
        self.assertIn("FAttachmentFastKey", mapping_cpp)

        # Verify MonolithPIE core diagnostic & stale boundary hooks exist and braces balance
        pie_cpp = PIE_ACTIONS_CPP.read_text(encoding="utf-8")
        self.assertEqual(pie_cpp.count("{"), pie_cpp.count("}"), "unbalanced braces in MonolithPIEActions.cpp")
        for token in (
            "size_limit_marker",
            "provider_binding_unhealthy",
            "record_size_limit_marker",
            "provider_stale_boundary_events",
            "LastBindingHealthy",
        ):
            self.assertIn(token, pie_cpp)


if __name__ == "__main__":
    unittest.main(verbosity=2)
