# MonolithPIE: attached PIE control and observation, v1

Implementation baseline: UE 5.8 C++ editor projects. `MonolithPIE` is an Editor module in
the existing Monolith plugin, with its own `pie` namespace. It requires no project Pawn
or Controller base class. No action in this module starts/stops PIE, changes a map,
possesses a different Pawn, changes PIE settings, or modifies an asset.

Implementation 0.2 adds configurable `reflection` and `runtime_animation` providers,
semantic key bindings and observation-based condition waits. The animation provider
is registered by `MonolithAnimation`; the core's default animation field remains
identity metadata. Managed Input Action injection, automatic authority pairing and
SavedMove receipts remain unavailable. Query `capabilities` on the **loaded** DLL,
including its project, process and module path, before attaching.

Persisted authoring shapes are in `Schemas/PIE/scenario.v1.schema.json` and
`profile.v1.schema.json`. Live validation additionally checks current FKeys, ownership
and provider options. Additive fields may retain v1; changed field meaning/type or
required fields need a new schema version. Provider payloads have independent versions.

## API

All object operations run on the game thread. Actions return without pumping the engine.

| `pie_query` action | Contract |
| --- | --- |
| `capabilities` | Actual implemented features, engine version, process id and registered providers. |
| `list_targets` | Exact live World/Controller/Pawn handles, paths, role, PIE instance and input eligibility. Up to 256 targets; truncation explicit. |
| `open_session` | Attach to `target_id`; `mode` is `observe` by default or `control`. Returns `session_id` and owner `control_token`. |
| `run_steps` | Validate and queue one complete `monolith.pie.scenario.v1` plan on a ready control session. Requires owner token. |
| `poll_session` | Read retained records after `after_sequence`, up to `limit` 1..32. Poll neither ticks the game nor samples objects. |
| `cancel_session` | Idempotently cancel a retained session, release its own inputs and finish its writer. Requires token; never stops PIE. |
| `close_session` | Cancel if active; forget only when `writer_finished`. `closed=false` means poll and retry. Requires token. |

The owner token is coordination, not a security boundary for users who can already
execute arbitrary Editor Python/C++. It is returned at creation and omitted from
evidence. Do not reuse another worker's target/PIE without that session's authorization.

`open_session` options:

- `observation_target_ids`: up to 8 additional exact handles; the primary is always sampled.
- `providers`: up to 8 unique provider names; custom data collection is opt-in.
- `provider_options`: an object keyed by requested provider names, up to 16Ki TCHARs;
  each provider validates its options before any session is attached.
- `wall_timeout_seconds`: 1..600, default 60, including time spent ready/paused.
- `sample_interval_seconds`: game seconds, 0..10, default 1/30. Zero requests each advancing world tick.
- `observe_game_seconds`: observe-mode duration, 0.001..120, default 5.

At most 4 active and 16 retained sessions. Close terminal sessions after reading them.
Control takes an exclusive lease on its actual PC. Legacy Monolith input holds,
spectator detach state and running smoke sessions block managed attachment. Legacy
input actions refuse an active managed control lease, and cooperative stop/map-load
actions refuse active managed sessions. This does not block human input, arbitrary
project code, console commands or independently executed Python.

## Input scenario

An example `run_steps` request (identifiers are illustrative):

```json
{
  "session_id": "from-open-session",
  "control_token": "from-open-session",
  "schema": "monolith.pie.scenario.v1",
  "steps": [
    {"op": "key_down", "key": "W"},
    {"op": "wait", "game_seconds": 1.0},
    {"op": "key_up", "key": "W"},
    {"op": "tap", "key": "SpaceBar", "hold_game_seconds": 0.05}
  ]
}
```

- `key_down` / `key_up`: digital FKey; releases must match a down in this plan.
- `tap`: down, positive game-time wait and up, expanded before execution.
- `set_axis`: non-mouse 1D FKey and finite `value` in [-1,1]; emitted each advancing target-world tick until changed/zeroed/cleaned up.
- `mouse_delta`: bounded finite `x` / `y`, submitted once with the actual tick delta.
- `wait`: finite `game_seconds` in [0,60]. Even zero crosses world steps.
- `wait_until`: JSON pointer `path` into the last retained frame, `compare`
  (`eq`, `gt`, `gte`, `lt`, `lte`, `exists`), a scalar `value` except for `exists`, and
  `timeout_game_seconds` (0.001..60, default 5). Missing/null/type-mismatched fields
  keep waiting; timeout fails and cleans up. Satisfaction emits the source sequence.

`bindings` maps up to 64 semantic names to actual FKeys. A step can use
`"binding":"move_forward"` instead of `"key":"W"`; specifying both is rejected.
Names are project configuration, not portable gameplay meanings. Validation resolves
all bindings before input and checks held-key ownership using FKey identity.

For example, after key down, wait for actual velocity rather than a guessed tool delay:

```json
{"op":"wait_until","path":"/endpoints/0/velocity/x","compare":"gt","value":100,"timeout_game_seconds":5}
```

Conditions are evaluated against the last successful post-actor sample, at the
configured sampling interval. They are not arbitrary function calls or precise
within-frame assertions. A field's presence alone does not prove its freshness.

There are 1..256 authored steps; unknown operations/step fields and numeric coercion
are rejected before any input. The entire plan is validated before side effects.
The first implementation dispatches **at most one step per advancing target-world
tick**. A wait starts on its own step; its completion does not dispatch the next
operation in the same tick. Therefore this is a minimum game-duration contract,
not exact millisecond timing or evidence that the Controller processed an input batch.

Input uses the selected local `PlayerController::InputKey`; UE 5.8 uses simulated
`FInputKeyEventArgs` with the owning platform user's primary device. Enhanced Input
projects go through their normal key mappings/modifiers/triggers/bindings. No gameplay
function or Action callback is invoked directly. The returned `handled_raw` value is
saved independently of dispatch and business success. This does not exercise window
focus, Slate/UMG interception or hardware routing before the Controller.

## Sampling, endpoints and clocks

World pre-actor tick dispatches steps; world post-actor tick samples actual objects.
World time must advance, and duplicate post callbacks at the same time do not create
extra samples. The Editor ticker is used only for wall timeout/expired target checks.
Repossessed/destroyed targets fail; no next-PIE or first-world fallback occurs.

Each sample includes the actual Actor location, rotation and velocity; CMC mode,
acceleration, velocity and ground/falling flags where available; and bounded Mesh /
AnimInstance identity metadata. Property availability does not imply action success.
Snapshots taken after the last authored operation precede automatic cleanup.

Additional endpoints are explicit **selections**, not a claim that two Pawns are
the same network player. Discovery exposes player ids and identities to assist the
caller, but a player id alone is not transport proof. A selected Authority in another
PIE World in this process is read directly. Its phase is
`other_world_latest_read_not_atomic`; timestamps belong to its own world. The local
controller remains the only injected endpoint. Independent processes are unsupported.

## Evidence and cleanup

Every session creates a new GUID directory under `Saved/Monolith/PIE/`:

- `manifest.json`: initial engine/project/target identities and attachment contract.
- `events.jsonl`: input calls, original booleans, plan and lifecycle records.
- `frames.jsonl`: continuous snapshots with endpoint identities and per-world times.
- `summary.json`: stop/cleanup receipt at writer-enqueue time, not a disk-flush proof.

`monolith.pie.record.v1` has a single increasing sequence across events and frames,
an exact string `engine_frame`, wall elapsed time, target world-step count and session
identity. In-memory evidence retains 256 rows. Poll reports oldest/latest/cursor,
`ring_gap` and `has_more`; a missing ring record is not an execution failure or a
fabricated success. Consult the persisted JSONL after the writer finishes.

A value-only FIFO writer owns disk handles. It uses a bounded 4 MiB queue plus a small
terminal-record reserve; overflow/write errors fail the session and appear in poll.
Rows are bounded to 65,536 TCHARs, sampling to 10,000 snapshots. Provider implementations
are trusted local C++ and must bound the work they perform before returning a row.

On completion, timeout, cancellation, end PIE or module shutdown, cleanup submits
releases/axis zeros only for this session's ledger. It does **not** flush all pressed
keys. Release submission is not proof that a paused/non-ticking Controller consumed
the release. A dead target is reported instead of touching another Controller.
`writer_finished=true` plus empty `writer_error` is the flush result available via poll;
the summary necessarily predates that result. Preserve poll's final writer status.
`business_result` remains `observations_only_not_analyzed` even when status is complete.

## Provider extension

Implement `IMonolithPIEObservationProvider` in an Editor module that depends on
`MonolithPIE`, then register/unregister it with `IModularFeatures` using
`IMonolithPIEObservationProvider::FeatureName()`. No project Pawn inheritance is needed.
`Observe` receives borrowed current World/Controller/Pawn objects and the read phase
on the game thread. Return a JSON value snapshot containing your own status, source
frame/update/evaluation identity and freshness. Do not retain UObjects, force animation
evaluation, fabricate missing fields or read concurrently mutating worker state.
Duplicate provider names are reported as ambiguous; unloaded providers are unavailable.

### Runtime animation

`runtime_animation` (`monolith.pie.animation.v1`) reads actual skeletal components,
main/linked/post-process instances, selected reflected variables, the current active
montage, relevant asset-player caches and state-machine caches. Options:

```json
{"variables":["Speed"],"include_linked":true,"bones":["hand_r"],"sockets":["weapon"],"max_instances":4,"max_players":16,"max_machines":8}
```

`component_name` selects an exact mesh name; otherwise at most eight meshes are read.
Limits are 1..32; variables <=32, bones/sockets <=16 each. Asset players require positive
cached blend weight, and only supported node base types are covered. Scan limit is 4096
node properties and 256 state indices per machine. Truncation and absence are explicit. A native AnimInstance may have
variables but no AnimClassInterface, and therefore no accessible blueprint graph.

Sampling never forces evaluation or waits on animation tasks. Parallel-evaluating
meshes/instances are skipped. Cached data is labeled
`latest_completed_cache_not_frame_verified`; bone/socket transforms similarly identify
the latest cached pose. Post-actor sampling is not an animation completion fence.
Players/state weights are not a complete graph trace or final-pose correctness proof.
Per-provider and total sampling duration are recorded to assess cost on each project.

### Reflection and project adapters

`reflection` (`monolith.pie.reflection.v1`) accepts 1..16 named `probes`. Each selects
`pawn`, `controller`, or a unique `component` by exact `component_name` and/or class path,
optionally traverses one `object_property`, and reads <=32 dotted struct property paths.
Structs require explicit scalar leaf paths rather than unbounded whole-struct export.
Integers are exact strings, floating values are finite numbers, unsupported/missing
values carry status. This does not enumerate arbitrary memory or mutate objects.

Up to eight explicit getters per probe may be invoked if declared Const/BlueprintPure,
with no input/out parameters and a single string/bool return. String getters require
explicit `json_paths` and valid bounded JSON; selected fields retain their original values.
A getter's declaration is a trusted project contract, not proof of no side effects.
Getter data owns its freshness: a stored equipment status string can still be stale.

For precision beyond these readbacks, implement the modular provider interface with
`ValidateOptions` and an explicit versioned schema. ARC class/getter names live in
`Profiles/PIE/arc-character.json`, never in generic C++ dependencies. SavedMove timestamp/
stage/acceptance semantics still require a project adapter and honest missing-record handling.

### Repeatable client and harness

`Skills/monolith-pie-testing/scripts/pie_client.py` uses the standard library MCP HTTP
transport. It requires an explicit URL and expected .uproject, verifies loaded identity,
and accepts an explicit current target. It records sanitized polls and finally closes
only its own session. It never starts/stops PIE. See the Skill for invocation.

`Scripts/create_pie_harness.py <fresh-external-directory>` materializes
`Templates/PIEHarness` as an independent UE 5.8 C++ project with a project-plugin junction.
It does not build or launch anything. Its Enhanced Input character exercises actual
W/SpaceBar mappings and reflected input/animation counters without a project-specific
Pawn base. The native animation fixture cannot itself prove blueprint graph-player coverage.

## Verification and rollout

`Monolith.PIE.Model.ScheduleAndEvidenceCursors` covers game-time stepping, hold/release,
duplicate/backward time, zero waits and cursor gaps/pagination. The same model can run
without UE by defining `MONOLITH_PIE_STANDALONE_TEST` for its test translation unit.
`Monolith.PIE.Validation.RejectBeforeLiveInput` exercises malformed plans and ownership
rejections before any live input, PIE start or asset mutation.

An independent UE 5.8.4 UBT/UHT build, loaded-module checks, native and actual blueprint
graph observations, same-process networking and owner cleanup have been exercised;
see [the dated validation report](../validation/2026-12-01-pie-harness.md) for exact
coverage and evidence. Fresh host-project acceptance after shared deployment remains
required before claiming that an existing Editor has the new module.
The ARC project's normal build entry is `build_and_start_arcraidersreverse.bat`;
do not use Live Coding or close another owner's Editor. ARC runtime tests use Entry.
