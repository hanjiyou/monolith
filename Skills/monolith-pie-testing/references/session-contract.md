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

Current built-in animation fields identify Mesh/AnimInstance only. A custom provider
must expose actual parameters/state/player coverage and its own freshness. Server
observation is limited to explicitly selected objects in this Editor process; no
automatic SavedMove/transport acceptance verification is built in.
