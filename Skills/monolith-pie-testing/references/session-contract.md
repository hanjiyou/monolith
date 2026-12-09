# Managed PIE v1 quick contract

Treat the loaded tool schema and `capabilities` as the authority; these are v1 examples.
The module supplies `pie_query` actions `list_targets`, `open_session`, `run_steps`,
`poll_session`, `cancel_session`, and `close_session`.

After confirming the exact authorized PIE target, open with its `target_id` and
`mode: "control"`. `observation_target_ids` may name additional discovered targets;
selection does not prove client/Authority pairing. `providers` is an opt-in array of
registered names. Observe mode is the default and cannot execute input steps.

The creation reply returns `session_id` and `control_token`. Supply both for run,
cancel and close. Poll needs the session id and an exclusive `after_sequence` cursor
(initially 0), with `limit` 1..32. Advance the cursor from `next_sequence` and consume
all pages while `has_more`. Preserve any `ring_gap`; the in-memory ring has 256 records.

Example plan body, merged with the returned owner identifiers:

```json
{
  "schema": "monolith.pie.scenario.v1",
  "steps": [
    {"op":"key_down","key":"W"},
    {"op":"wait","game_seconds":1.0},
    {"op":"key_up","key":"W"},
    {"op":"tap","key":"SpaceBar","hold_game_seconds":0.05}
  ]
}
```

`set_axis` takes a non-mouse 1D `key` and `value` in [-1,1], held until zero/change/
cleanup. `mouse_delta` takes bounded `x` and `y` increments once. Key names must match
the project's bindings; W/SpaceBar here are examples, not portable gameplay meanings.

One plan per control session, 1..256 authored steps. Waits use game seconds, at most
60 per wait. The implementation dispatches at most one expanded step per advancing
world tick, so tap edges cross ticks and requested durations are minimums, not exact
input-processing or physics-frame counts. The wall timeout (default 60, max 600) also
covers paused/ready time. Controller input consumption has no exact receipt in v1.

On stop, retain `status`, `stop_reason`, `cleanup`, `writer_dropped_records`, final
`writer_finished` and `writer_error`. `complete` does not mean business PASS. Poll
until the writer finishes, then close; a close response with `closed: false` needs a
later retry. Preserve `evidence_directory` (manifest/events/frames/summary). The disk
summary is queued before flush, so the final poll is the writer's completion receipt.

`bindings` can map semantic names to FKeys; steps use `binding` instead of `key`.
`wait_until` evaluates a JSON pointer into the last sampled frame. For example:

```json
{"op":"wait_until","path":"/endpoints/0/velocity/x","compare":"gt","value":100,"timeout_game_seconds":5}
```

Comparisons are eq/gt/gte/lt/lte/exists; only eq accepts bool/string values. Missing/null
or wrong-typed data keeps waiting; timeout is failure. Satisfaction records the source
sequence. Sample cadence limits responsiveness; neither waiting nor exists proves freshness.

## Native heading and planar movement

Require `native_face_yaw` or `native_move_to` in the loaded capabilities before
submitting the corresponding step. These use current ControlRotation yaw and
Pawn world XY on the leased Client or other eligible local input target. Movement
uses the existing `InputKey` path, with no obstacle routing. The project must
map MouseX to heading and movement keys relative to that heading.

```json
{
  "schema": "monolith.pie.scenario.v1",
  "bindings": {"mouse_x":"MouseX","forward":"W","backward":"S","left":"A","right":"D"},
  "steps": [
    {"op":"face_yaw","target_yaw":175,"tolerance_deg":2,"timeout_game_seconds":4},
    {"op":"move_to","target_location":{"x":250,"y":-120,"z":100},"tolerance_cm":15,
     "timeout_game_seconds":8,"final_yaw":90,"final_yaw_tolerance_deg":2,"allow_strafe":false}
  ]
}
```

Both steps require `mouse_x` mapped to `MouseX` and a game timeout in (0, 600]
seconds. Optional `max_mouse_delta_per_tick` defaults to 32 and accepts (0, 10000].
`yaw_gain` supplies a signed nonzero degrees-per-MouseX-unit mapping. Omit it to
probe and learn the signed gain from observed rotation. Heading completion
requires two consecutive advancing ticks within tolerance.

`move_to` requires finite X/Y and a digital `forward` binding. `allow_strafe`
defaults to false, which turns toward the goal before advancing. True projects
the target onto the current heading axes and also requires distinct digital
`backward`, `left` and `right` bindings. Optional finite Z is reported only. Within
`tolerance_cm` the step releases its movement keys and can finish an optional
`final_yaw`. The defaults are 15 cm and 2 degrees. The arrival radius is sampled
before any final turn. Movement inertia can change the final sampled location.

Navigation owns its submitted key edges and MouseX pulse for the current step.
An overlapping held movement key is rejected. On success it releases the step's
keys and zeros its axis. Timeout, cancel and close use session cleanup, which
also reports if the original target is unavailable. Failure reasons include
`face_yaw_game_timeout` and `move_to_game_timeout`. The session wall timeout
still applies independently.

## Offline analysis

```text
python pie_analyze.py audit managed_attempt.jsonl Saved/Monolith/PIE/<id> --markdown
python pie_analyze.py metric frames.jsonl bone-to-bone --a rig.a.position --b rig.b.position --endpoint-index 0
python pie_analyze.py metric frames.jsonl bone-to-plane --a rig.a.position --plane=-z=528 --target-id <id>
python pie_analyze.py assert frames.jsonl --path probe.value --range 0 3 --where 'phase=="ready"'
python pie_analyze.py window frames.jsonl --on-change phase --from idle --to active --before 4 --after 10 --value-path probe.value --target 0 --threshold 0.1 --csv change.csv
```

Paths are relative to the selected endpoint, with `frame.` for record fields.
Use numeric list indexes or unique names. `--role` accepts Unreal role names or
numbers. `--spec` takes a JSON object with optional `select` (endpoint, role,
target and filters), `metric` (kind, a, b, axis or plane), or `checks` (path, op
and operands). Assertions require zero failures and at least one checked sample.
`abs_delta_lt` compares against `value` when supplied, otherwise against the
preceding selected sample of the same endpoint. Missing evidence fails assertions.

Audit distinguishes sampled `owned_key_states` from later digital input replay.
Replay describes submitted edges. It never establishes controller consumption.
Unknown completion/close evidence or an incomplete replay yields null as appropriate.
Disk frame sizes exclude newlines, while client-embedded records are measured
after compact UTF-8 re-encoding. Window summaries report the first observed
post-change excursion and elapsed game time from the change to its recovery.

## Client viewport screenshots

Run `python pie_capture.py --url <authorized-mcp-url> --expected-project <project.uproject> --spec <views.json>`.
The spec is an array (or a `views` array) of objects with `name`, `pitch`, `yaw`,
`roll`, `output_path`, `res_x`, `res_y` and `settle_seconds`. Output paths must be
fresh and on storage visible to both the client and the Editor. Use `--target`
for an exact discovered Client handle if needed.

The loaded `client_capture_viewport_guard` verifies that the screenshot API's
active Level Editor viewport belongs to one local Client player. Use embedded PIE
with an eligible active viewport. Keep that viewport active and the input lease
idle for the duration. The tool rejects Authority and checks viewport ownership
again after each PNG. It returns dimensions and SHA-256 and attempts to restore
ControlRotation in `finally` even when capture fails. If the Client disappears,
the tool reports the restoration failure without targeting another controller.

`open_session.providers` can select `runtime_animation` and `reflection` when listed
in the loaded capabilities. `provider_options` is keyed by selected provider name.

```json
{
  "providers":["runtime_animation","reflection"],
  "provider_options":{
    "runtime_animation":{"variables":["Speed"],"bones":["hand_r"],"max_players":16},
    "reflection":{"probes":[{"name":"runtime","target":"pawn","properties":["bReady"],"functions":[{"function":"GetStatus","json_paths":["phase","source_frame"]}]}]}
  }
}
```

Animation reads actual main/linked/post-process instances, the current active montage,
positive-weight asset-player caches and state-machine caches. Native classes may lack
AnimClassInterface. Defaults: <=8 meshes, 4 instances/mesh, 16 players and 8 machines;
node scanning is bounded to 4096. Variables <=32, bones/sockets <=16 each. Limits and
truncation are explicit. `component_name` narrows to an exact mesh name. Parallel-running
instances are skipped. No evaluation is forced: freshness is latest completed cache,
not verified current-frame pose. These caches do not expose every kind of anim node.

Reflection probes select pawn/controller or a unique component by exact name/class,
optionally one `object_property`, and explicit dotted struct fields. Integers preserve
precision as strings. Getters require declared Const/BlueprintPure, no input/out params,
single bool/string return. String returns require selected JSON paths; the getter's
declaration and freshness are project contracts, not guarantees from reflection.
Configuration uses names/paths, so project classes never become core C++ dependencies.
For detailed custom receipts use a modular provider with a versioned schema instead.

Basic animation fields still identify Mesh/AnimInstance only. Providers
must expose actual parameters/state/player coverage and their own freshness. Server
observation is limited to explicitly selected objects in this Editor process; no
automatic SavedMove/transport acceptance verification is built in.
