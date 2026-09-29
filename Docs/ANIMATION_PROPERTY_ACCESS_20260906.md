# Exact graph identity and Property Access preflight

> Correction after checking the user's common rules: the partial-parent consumer mode described below was not compliant with Docs/plan_UEAutoImport.md section 16. KeepIncompatibleParentBindings now rejects execution, and the finalizer requires the public rebuild write gate. The prior real-asset save/compile observations remain factual, but they are not strict contract acceptance. ABP_Aiming strict reimport is currently blocked by parent/type evidence. See STRICT_REIMPORT_STATUS.md in the workspace evidence directory. The Monolith graph APIs are unchanged by this correction.

## Scope and integration

This is a generic Monolith change, with no ARC class/member names in plugin code. Preserve existing local changes when rebasing upstream. Source files:

- Private/MonolithBlueprintInternal.h: list identity helper, exact-path graph resolution, ambiguous short-name rejection.
- Private/MonolithBlueprintActions.cpp: nested graph identity in list_graphs.
- Private/MonolithBlueprintNodeActions.cpp: add_property_access_node dry_run; conservative BlendSpace sample compiler guard.
- Private/Tests/MonolithGraphIdentityTest.cpp: exact nested paths, duplicate-name rejection, unique-name compatibility and no display-name-based restriction.

## API

`blueprint.list_graphs` adds `graph_path`, `graph_class`, `schema_class`, `property_access_policy` to every entry. Existing names remain. APIs using the shared FindGraphByName accept the exact graph_path through their existing graph_name parameter. Ambiguous short names now return no match instead of silently selecting the first graph. Not every graph API uses that shared resolver; this is not a claim that all actions gained a separate graph_path parameter.

`blueprint.add_property_access_node` accepts `dry_run=true`: no node is added to Graph.Nodes and no package is marked dirty. A transient node resolves the requested path and returns path_resolved, graph_compatible, can_author, compile_verified=false and the Property Access data. This is preflight, not compile or thread-safety proof. The transient UObject is collectible and is not a saved asset.

BlendSpace sample graphs are recognized by actual UClass ancestry (`/Script/AnimGraph.AnimationBlendSpaceSampleGraph`), not Sample display names. A conservative compiler policy rejects authoring there, and preflight returns can_author=false. This is a known-target-engine policy (UE 5.7.4), not a claim that every UE version intrinsically forbids Property Access in these graphs. Revalidate this restriction on engine upgrades. Other graph types return requires_path_and_compile_validation, not unconditional support.

Evidence: UE PropertyAccessAnimBlueprintBinding.cpp CanBindToContext only checks UAnimBlueprint; that menu compatibility alone does not prove compilation. ARCProject saved log ARCReimportLatest-ResetAiming.log lines 979-982 records Unexpected node type K2Node_PropertyAccess. BlendSpace graph compilation has a separate clone/expansion route in AnimGraphNode_BlendSpaceGraphBase.cpp. We did not reproduce that historical error by deliberately injecting a forbidden node into the formal asset.

## Consumer changes outside this independent repo

AssetPipeline/UEImport/Prepare-AnimBlueprintExpressionStage.ps1 uses exact paths and compiler policy instead of Sample-name regex. The expression finalizer also inspects every exact graph before deciding a group is restricted. Metadata is required; an older Monolith blocks the new reconstruction path.

The common parent auditor has opt-in ReportOnly: reports retain passed=false on gaps; only the final exception is suppressed. The finalizer has explicit KeepIncompatibleParentBindings: groups may reconstruct only when all declared sources have compatible audit records and all getter graphs pass the restriction gate. Missing or unlisted sources stay proxies. Default whole-contract failure remains. ARC profile orchestration consumes this generic rule; no parallel ARC editor node implementation was added. The existing finalizer filename remains ARC-named and has not been fully relocated in this change.

## Validation

- Module suffix 9061 build succeeded; deployed DLL SHA256 597CCDDC3AF124B8F395377942E44562EC708756267A0562771B22A73D0AFEDE.
- Monolith.Blueprint.Graphs.ExactIdentity automation passed in the real editor.
- Formal ABP_Aiming: all 16 exact graphs read; 119 getter nodes / 66 variables. Three distinct Sample graphs were resolved separately. Main graph preflight resolved bIsLocalClient; all three sample preflights returned the conservative restriction. Dirty package inventory unchanged.
- Parent audit: 46 paths, 24 compatible, 22 missing target-parent paths; default finalization correctly failed before asset changes.
- Explicit partial finalization rebuilt 5 groups as 10 Property Access nodes and 7 call/operator nodes. Variables 66 -> 61. All five targets retained; compile zero errors/warnings, asset and binding database saved. Remaining proxies are not advertised as fully recovered native behavior.
- Fresh editor PID 23792 reloaded the saved asset: full main-graph export matched, five target links survived, all 10 Property Access paths resolved, 61 variables and zero compile errors/warnings. Repeat preflight proposed zero additional reconstruction groups.
- Six targeted regression tests passed: ExactIdentity, Layout.PureGraphAndCycle, Layout.ConsumerAndHiddenPins, Pins.ResolveReflectedArrayElement, Select.ResolveEnum and Select.ResolveTypedInt. See ReloadEditor.log.

Workspace evidence: E:/Learn/YouXiBreak/CodexTmp/MonolithPropertyAccess_20260906. Final disk-reload verification is recorded separately in Aiming-reload-verification.json; do not infer it merely from a save acknowledgment. No asset backup, commit or upstream push was made. User visual acceptance remains required.
