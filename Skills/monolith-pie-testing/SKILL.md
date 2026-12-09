---
name: monolith-pie-testing
description: Drive an authorized Unreal PIE player through Monolith managed key-input sessions, collect movement and runtime animation evidence, and extend project readbacks with profiles/providers. Use for repeatable gameplay input tests; asset authoring and independent server processes use other workflows.
---

# Managed PIE input and observation

Use the connected Monolith instance for the intended Editor/project. Discover the
`pie` namespace and inspect each action's current schema before calling it. Read
`capabilities` from the loaded module: source code or a successful build is not proof
that the running Editor has this version. If the namespace is missing, report that
the editor/plugin needs the appropriate build; do not silently replace a managed
session with arbitrary gameplay function calls or a per-run generated input bridge.

For a self-contained HTTP client, use `scripts/pie_client.py`. It requires the exact
authorized endpoint and expected .uproject before any session can open:

```text
python <skill>/scripts/pie_client.py list --url http://127.0.0.1:<port>/mcp --expected-project <project.uproject>
python <skill>/scripts/pie_client.py run --url http://127.0.0.1:<port>/mcp --expected-project <project.uproject> --target <fresh-id> --profile <profile.json> --scenario <scenario.json> --output <fresh-evidence.jsonl>
```

Select targets from the actual discovery; never copy historical ids or ports between
projects. The client merges profile key bindings/provider configuration with a scenario,
records poll replies without owner tokens, and cancels/closes its own session on errors.
It leaves PIE lifecycle with its existing owner. A configured external evidence path
must be fresh to preserve earlier results.

Copy `assets/profile.example.json` and `assets/move.example.json` as starting points,
then verify keys and provider availability on the actual project. They describe a key
movement attempt, with no assumption about what W means or whether the Pawn moves.

Read [the v1 session contract](references/session-contract.md) when authoring steps,
adding observation targets/providers, or interpreting timing and writer status.

## Offline evidence and authorized screenshots

- `scripts/pie_analyze.py` reads saved sessions and frames without contacting PIE.
  Use `audit` for writer and input cleanup evidence, `metric` or `assert` for
  declarative measurements, and `window` for transition CSVs and recovery times.
- `scripts/pie_capture.py` captures named views from a verified local Client.
  It requires the authorized endpoint, expected project and a fresh PNG path
  per view. It restores the original Client rotation after the capture batch.
  Use only when you own the Client camera and can keep its viewport active.
- For navigation plans, check the loaded capabilities for `native_face_yaw` and
  `native_move_to`. Supply the project's actual mouse and movement bindings.

## Operate the session

- Confirm authorization/ownership of the intended PIE and its project/map. Creating
  an attached session does not grant ownership of another worker's PIE. Honor project
  instructions for builds and scenes; the plugin itself does not hard-code a map.
- Call `list_targets`; bind the exact returned target handle and verify its actual
  World/PC/Pawn paths, local control and role. Never select the first PIE world blindly.
- Open `mode: control` for input, or `observe` for sampling only. Retain the returned
  session id and owner token; keep the token out of deliverable evidence/reports.
- Submit one complete `monolith.pie.scenario.v1` plan using `run_steps`. Use actual
  FKeys or semantic `bindings` valid for that project. A key plan traverses the project's input mappings;
  direct Input Action injection has a different contract and is not implemented by
  this managed-session version.
- Poll with the returned exclusive sequence cursor. The plugin advances steps and
  samples inside the engine; do not sleep/block the Editor or issue tool calls per
  physical/animation frame. Distinguish game duration from wall timeout.
- On completion/failure/cancellation, preserve records and poll until the writer
  finishes. Record any writer error or ring gap. Close the session only after reading
  its final status; `closed: false` means it is still draining and should be retried.
- Cancel this session on interruption when possible. Release only its resources.
  Attached sessions never authorize stopping PIE or restoring someone else's settings.

## Interpret the evidence

Keep input submission, raw handled boolean, motion execution, animation state and
visual appearance separate. `complete` means the observer/plan reached its end;
`business_result` is still observations-only until the relevant evidence is analyzed.
False `InputKey` return does not by itself establish failure or success.

Basic animation output is identity metadata. Request the loaded `runtime_animation`
provider for actual parameters/state/player caches. Configure `reflection` for explicit
project properties and declared read-only JSON/bool getters. Read the reference for
options and freshness limitations before adding probes. Do not
call metadata-only snapshots a complete animation-graph observation. Where final
pose, item grip or visibility matters, obtain appropriately owned camera evidence.

For server movement, select the exact Authority target in the same Editor process
as an additional observation target. Verify player/owner identity; discovery does
not automatically prove pairing. Two reads are not atomic, and shared frame numbers
are not SavedMove acceptance proof. Precise timestamp/stage receipts require a
project provider. Missing, stale or truncated data remains unknown/uncovered.

Preserve original JSONL/FAIL records and analyze separately. Report what was actually
built and exercised, including any untested runtime or cross-project limits.
