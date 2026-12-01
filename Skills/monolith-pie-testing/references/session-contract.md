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
