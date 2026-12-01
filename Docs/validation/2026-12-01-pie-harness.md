# PIE implementation 0.2: independent harness validation

Tested C++ source: `60877e293b0f51fd823b9f6f21fe170a9f27bb77` (including foundation
`1b1ba7a`). Engine: UE **5.8.4-0+UE5**, Win64 Development Editor, MSVC 14.44.35225.
Validation project: `F:/Work/MonolithPIEValidation_20261201/PIEHarness.uproject`.
Project plugin junction: `F:/Work/MonolithPIEDev_20261201_1b1ba7a`.

## Build and loaded identity

Build01 failed on variable shadowing in readback and an existing Blueprint comment-view
global colliding with a UE template local. Both were fixed; the failed log is preserved.
Build02 completed normally, **exit 0**, in 116.01 seconds. It used `-UsePrecompiled
-NoEngineChanges -NoHotReloadFromIDE -WaitMutex -NoUBA -NoXGE -NoFASTBuild -NoSNDBS
-MaxParallelActions=1`. Its exported plan had 17 actions and 47 output paths, all within
the independent project (the plugin junction was verified). No shared Engine object,
PCH, DLL or modules-manifest output was planned or executed.

`Saved/build02.log`, `build02-plan-check.json` and `build02-artifacts.json` retain the
log, plan fingerprint and 22 artifact hashes (21 plugin modules plus the fixture).
BuildId was `4d083490-0a0a-44c6-8167-6a627906043c`.

Own Editors 119560 and 13184 ran sequentially, using 19358, Hidden/NullRHI/NoSound and
MaxFPS20. OS process/creation/command-line and listener ownership were checked before
RPC; loaded capabilities matched PID/project/version. All 22 loaded module paths and
their backing-file hashes matched the build receipt. These checks do not hash memory.
No Arc/Rhea endpoint, process, world, input or asset was used.

## Results

| Case | Actual result |
| --- | --- |
| Engine automation | 3/3 passed: scheduler/cursors, reject-before-input validation, FIFO writer drain/flush. |
| Client | 5 isolated Python tests passed: identity mismatch, owned cleanup, final writer receipt, evidence preservation, multiline SSE/session headers. |
| JSON authoring | 5 profiles/scenarios validated; 3 invalid examples rejected. Skill validator passed. |
| Single-player | 32 samples; actual Enhanced Input binding counters: W down/up 1/1, jump 1; Actor moved 133.39 cm, horizontal speed reached 400 then stopped. Native animation update count advanced by 31 and speed changed. |
| Same-process client/server | 32 samples with explicitly selected AutonomousProxy and dedicated-server Authority, same player id, different worlds. Client/server moved 132.56/133.84 cm and both reached 400. Authority refused control mode. No server key was injected. |
| Live blueprint graph | Own reference-pose ABP on the native fixture. Client and server each yielded 32 actual sequence-player and state-machine rows: fixture asset, positive weight 1, changing asset time, `FixtureMachine/FixtureActive` state with weight 1. Bone01 cache was available; missing bone/socket stayed unavailable. |
| Getter boundaries | Declared pure JSON/bool getters read successfully; mutating getter, input parameters, unsupported return type and string getter without paths were rejected. Forbidden getter call counter remained 0. |
| Cancellation/lease | Duplicate control lease rejected; owner cancellation submitted its W release; a subsequent actual sample showed ForwardHeld=false. Lease could be reacquired and closed. |
| Condition timeout | Missing observation failed with `wait_until_game_timeout`, preserving the failure and its own-key cleanup. Successful movement/stop waits each referenced an existing source sample. |
| End PIE | Ending owned PIE while a key was held cancelled/drained its session with `PIE_ended`; old target handle rejected, targets empty, session closed. Teardown receipts do not prove input consumption. |
| Ring/persistence | 320 samples overflowed the 256-record ring; oldest retained sequence 67 and explicit ring_gap=true. Disk sequences remained continuous, writer finished without error, session closed. |

The three movement runs each had 4 actual InputKey calls, 2 satisfied condition receipts,
continuous on-disk sequences, final writer_finished=true and closed=true. All handled
booleans happened to be true in these runs; the contract still treats this independently
from movement/business outcomes. Maximum recorded total snapshot cost was 1.16 ms for
single-player, 0.87 ms for the native dual-endpoint case, and 1.39 ms for the tiny graph
fixture. These are fixture observations, not project-wide performance guarantees.

## Evidence and cleanup

Raw session directories under this validation project's `Saved/Monolith/PIE/`:

- Single: `098CCC94492FC9C38FE51F8864470B11`
- Network: `9C286E724AE07BD228E7198448B933C6`
- Graph: `02B7940C42163F593420CD8847EAEF1F`
- Ring gap: `DED9267844AD5E77504E0686D5397784`

`Saved/harness-validation.json` records assertions over the unmodified JSONL.
`session-safety.jsonl`, `end-pie-cleanup-result.json`, final client polls and
`Harness-cleanup-check.json` retain owner cleanup and disk receipts. Own PIE was stopped,
known sessions drained/closed, targets emptied and each own Editor quit normally.
PID 13184 exited and 19358 stopped listening. No unknown object cleanup is inferred
merely from process exit. Source/shared deployment remained unchanged during these tests.

## Limits and next host acceptance

NullRHI exercised actual native animation updates and the fixture graph, but provided no
rendered image/visual-pose acceptance. Readbacks retain latest-completed-cache freshness;
they are not verified current-frame final poses. Same-process reads are not atomic and
do not establish SavedMove timestamps/stages/acceptance. Independent processes, UE 5.7,
Legacy Input-specific bindings, and linked/postprocess/montage positive cases were not
exercised. ARC profiles are configuration examples with missing/stale data kept explicit.

Shared plugin integration and fresh Arc `/Game/Levels/Entry` acceptance still require
the coordinated deployment window; this independent PASS does not claim that the old
shared Editor already contains the new module. Use the normal Arc launcher, no Live Coding.

Subsequent shared deployment and actual Entry acceptance completed on 2026-12-02;
see [the separate integration receipt](2026-12-02-shared-integration.md). The independent
test scope and limitations above remain unchanged.
