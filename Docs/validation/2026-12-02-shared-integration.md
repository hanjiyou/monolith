# PIE 0.2: shared Engine plugin and Arc acceptance

Completed 2026-12-02 (Asia/Shanghai). C++/descriptor source:
`7faa12633db84c6e4a98662c2737e3b3cb1e0272`, identical to the independently tested
`60877e2` in those files. Canonical plugin:
`F:/Work/UnrealEngine/Engine/Plugins/AI/Monolith`.

The plugin is now built and loaded in the real Arc Editor. The installed companion
Skill is `C:/Users/Administrator/.codex/skills/monolith-pie-testing`; its client binds
an explicit endpoint/project and uses managed sessions rather than project-specific
per-run input bridges. Project extension remains profile/provider configuration.

## Build and deployment

The original master remains `bb23f5cb923ca2bb06d7cacca5599c309cbb27bb`. Frozen source
was imported through a local-path fetch and ordinary fast-forward to
`integration/pie-observation-20261202`. No remote, push, reset, clean, Engine source
change, Live Coding or Harness DLL copying was used.

After the owners normally released the old Arc/Rhea Editors, verified outside-engine
backups preserved 51 baseline files, the complete 2647-file plugin Binaries/Intermediate
snapshot, and the 17 Arc binary files. Rollback branch
`rollback/pie-pre-integration-20261202` retains the old source. Backups and raw evidence:
`F:/Work/MonolithPIEIntegration_20261202_1`.

Two full ForeignPlugin action plans were rejected before execution because their
metadata actions included unrelated Engine/plugin manifests. The final independent
minimal C++ Editor host used the exact canonical ForeignPlugin and all 21 descriptor
module names. Its reviewed plan contained 40 Compile + 42 Link actions, all outputs
and deletion paths inside this plugin or the independent host. The local, single-action
build completed **exit0 in 314.89s**. All 21 DLLs and 21 import libraries were actually
linked; 87 existing Engine link-library dependencies were recorded. CommonUI and the
other existing optional-integration macro values were preserved.

Module filtering alone does not complete deployment. The unmodified official UBT
`WriteMetadata` mode then consumed a strictly scoped, preserved derivative of UBT's
original metadata. Its only manifest path was this plugin's `UnrealEditor.modules`;
VersionFile/Receipt/ReceiptFile were null, load-order outputs empty, and the module
mapping was the original UBT 21-entry object. The existing Engine BuildId was read
fresh and retained, with UBT's original typed Version object. No .modules file was
hand-edited. An initial engine-external serialization proof failed before writing;
its corrected proof and actual canonical generation both completed exit0. Both logs
and inputs remain available.

- Engine/plugin BuildId: `4d083490-0a0a-44c6-8167-6a627906043c`.
- Plugin modules SHA256: `d8fd8ca2ca3e05be92a7775bedf7e21ffc1814e60c64840cae8838e83fe039ed`.
- Scoped metadata input SHA256: `c521eef4f0773c1953c3ad668ba851979788e958367240dbb56c85344904e67c`.
- Shared Engine version/modules/PCH and 853 external metadata paths remained byte-identical.
- Shared binary changes stayed in Monolith; the authorized managed Rules caches and
  plugin/host build outputs were also updated.

Arc itself used only its unchanged `build_and_start_arcraidersreverse.bat`. Both normal
preparation and full build returned success. The new Editor was PID139900, incarnation
`2026-12-02T00:38:32.9071100+08:00`, with port17779 owned by that PID. All 21 OS-loaded
Monolith module paths and backing-file hashes matched this build; actual capabilities
reported implementation0.2.0 and both runtime_animation/reflection providers. These
are loaded-path/disk-hash receipts, not hashes of relocated in-memory images.

## Entry acceptance

No scene, spawn, production source/asset/configuration or play setting was edited.
The existing PIE_Client setting produced same-process client/Authority worlds.
Both targets were selected explicitly by world/PC/Pawn paths, role, unique player id256
and Pawn class; no first-world fallback or server key injection was used.

One managed scenario waited, submitted W down, held at least0.35 game seconds, submitted
W up, and observed another0.6 game seconds. It produced22 samples per endpoint:

| Observation | Client | Same-process Authority |
| --- | ---: | ---: |
| Horizontal displacement | 104.5602cm | 104.5604cm |
| Peak sampled horizontal speed | 272cm/s | 303cm/s |
| Final horizontal speed | 0 | 0 |
| Main ABP_Master update-counter delta | 69 | 69 |
| Ground-result input strength range | 0..1 | 0..1 |
| Cached pelvis/head/hand_r rows | 66 | 66 |

W down returned raw handled=false and W up returned true; actual motion and project
runtime input-strength changes established execution independently of that boolean.
Actor/CMC, real animation instances/caches and declared read-only project getters were
read. The maximum total measured snapshot cost was8.61ms for this specific profile/run;
it is not a project-wide performance guarantee.

The four-instance bound truncated linked-instance coverage on all22 frames. Supported
linked state-machine rows included available and uninitialized states; main ABP player
rows were empty. No full animation-graph, current-frame final pose, rendered visual-pose,
original-presentation recovery, SavedMove/transport acceptance, atomic dual-read or
independent-process claim follows from this test. Sampling/world-step counts are not
physics or animation-frame receipts.

## Persistence and final state

Raw evidence is under Arc `Saved/Monolith/PIE/37584AE74C0ED4D510527E85A4CC3A14`.
The integration directory retains `entry-move-client.jsonl`, `entry-validation.json`,
`build03-artifacts.json`, `metadata-deploy.json`, `arc-loaded-verification.json` and
`entry-cleanup-verification.json`. Disk sequences1..27 were continuous, no ring gap or
writer drop occurred, the final poll confirmed writer_finished=true with no error, and
close_session confirmed closed=true. The earlier queued summary's writer_finished=false
is preserved and is not substituted for the final completion receipt.

Owned key state was empty, the owned session closed, and owned PIE stopped. Fresh Entry
state had no game world/targets or dirty content/maps. Five play settings and all25
protected PlayerStart/Traversal actors matched before. D's28 frozen source/asset inputs
and Build11 project DLL `E922C470...E4F0C7C` remained unchanged. No Python callback was
registered and no play setting was written by F. The fresh Arc Editor was left open
in Entry; Rhea restoration belongs to its owner through B.

For rollback, normally release only the owned new Editor, retain failure evidence,
ordinarily switch clean source to the preserved rollback branch, and restore the exact
verified affected outputs from the outside-engine backup. Retain the implementation
branch/archive and avoid unrelated files or other owners' processes.
