# Animation graph editor consolidation and layout

Date: 2026-09-05. Upstream baseline: `e67544caa9e11569e87c1a4f616568544822d8b6`.
Repository: Monolith (independent of the consuming project).

## Ownership contract

Monolith owns graph/node/Pin/state/transition creation, property writes, connections,
layout, compilation and saving. A game adapter supplies descriptions, reflected
class paths, resources and compatibility policies. Game runtime node implementations
remain in their own plugin. Monolith must never hardcode Pioneer/ARC resource paths.

## Change ledger

This working change extends `blueprint.auto_layout`; it does not add a competing
ARC formatter. Changed file: `Source/MonolithBlueprint/Private/MonolithBlueprintLayoutActions.cpp`.
Added regression: `Source/MonolithBlueprint/Private/Tests/MonolithGraphLayoutTest.cpp`.

- Added `graph_path` to select nested graphs without ambiguous short names.
- Added `all_graphs` to enumerate nested graphs once, preflight with dry runs, then apply.
- Added `dry_run` returning proposed coordinates without dirtying the asset.
- Replaced exec-entry-dependent layering with topological longest-path layering.
  Pure data and Pose-shaped graphs now have ordered columns. Back edges are excluded
  only from the layout dependency graph; actual Pin links remain untouched.
- Included existing reroute nodes in placement/dependencies instead of dropping their connections.
- Column offsets account for the widest node; height estimates respect explicit NodeHeight.
- Stable sorting preserves tie order. Per-graph transactions record node/comment changes.
- No implicit save. The caller owns saving. `all_graphs` uses the built-in formatter.

Usage (blueprint_query):

```json
{"action":"auto_layout","params":{"asset_path":"/Game/Example/ABP_Example","all_graphs":true,"dry_run":true,"formatter":"monolith"}}
```

Set `dry_run` to false to apply. For one graph omit `all_graphs` and supply an exact
`graph_path` or unique `graph_name`. Importers call after all expressions and links
are created, before the final save. The same action handles standalone formatting.

## Existing interfaces to reuse for migration

| Legacy editor operation | Monolith interface / disposition |
|---|---|
| Blueprint creation | animation.create_anim_blueprint |
| Generic animation node creation and Pins | animation.add_anim_graph_node (node_class supports loaded subclasses) |
| Pose connections | animation.connect_anim_graph_pins |
| Node properties / optional pins | animation.set_anim_graph_node_property / add_anim_graph_node expose_pins |
| State machine / state / transitions | animation.create_state_machine, add_state_to_machine, add_transition, set_transition_rule |
| Cached pose nodes | animation.add_save_cached_pose, add_use_cached_pose |
| State result / root links | animation.set_state_result_source, set_output_pose_source |
| Layout | blueprint.auto_layout, shared standalone and import completion |
| Compile / save | blueprint.compile_blueprint, save_asset |
| ARC node aliases and resources | caller profile / class mappings; never migrate hardcoded fallback paths |
| Conduits | animation.add_conduit already exists; reuse it |
| Custom transition graphs, embedded BlendSpace samples, full cooked defaults | must audit coverage and extend Monolith before retiring legacy builder |

## Migration status and validation gates

The old ARCGenericAnimBlueprintReconstructor is NOT yet retired. Current import
orchestration duplicates a prebuilt staging Blueprint, then reconstructs expressions
through Monolith. This is not a full source-to-graph Monolith migration.
Do not delete the legacy builder until a clean import with no staging Blueprint
reproduces all node/Pin/link/default/state/transition contracts.

This patch fixes general layout infrastructure; it does NOT claim pin-position-aware
branch lanes, SCC state grouping, measured Slate geometry, wire obstacle routing,
collision-free selected/new_only placement, or screenshot validation. No original
game numeric equivalence is implied by layout or compile success.

Regression test: `Monolith.Blueprint.Layout.PureGraphAndCycle` checks a shared-feeder
pure DAG, wide node spacing, dry-run immutability, deterministic proposals, cycle
termination/link preservation, duplicate graph names, and recursive graph selection.
Compilation and execution status must be recorded after running, not inferred.

### Validation recorded on 2026-09-05

- UE 5.7.4 C++ compile (`-Module=MonolithBlueprint -NoLink`): passed.
- Suffixed DLL build (`-ModuleWithSuffix=MonolithBlueprint,9051`): passed.
- Isolated host, new DLL explicitly copied under its module name: regression
  `Monolith.Blueprint.Layout.PureGraphAndCycle` passed (1 found, 1 executed).
- Initial engine-host run found 0 tests because its module manifest still selected
  the old DLL. It is explicitly NOT counted as a passing validation.
- PowerShell parser: four modified/added scripts passed.
- Old live-server capability preflight: correctly blocked before calling layout.
- Extended regression (actual apply, preserved shared links, repeat apply moves
  zero nodes) also passed in isolated host: `LayoutApply.log`, 1 test executed.
- Validated DLL deployed to standard `Binaries/Win64/UnrealEditor-MonolithBlueprint.dll`.
  SHA256: `D19DBD2A9AEA96521228AD72F7AF5D02F9AF2665AAF61165D57EDA9EAE068563`.
  Old binary retained as `UnrealEditor-MonolithBlueprint.pre-layout-20260905.dll.bak`.
  To roll back after closing the editor, restore that backup to the standard name.
- The active editor still holds the old DLL; restart/reload is required before
  it can serve the new parameters. No ARC assets were saved by these checks.

Consumer integration (outside this repository): `AssetPipeline/UEImport/Format-AnimBlueprint.ps1`
provides standalone preview/apply/save; `AnimBlueprint.Monolith.Common.ps1` owns
capability checks and shared calls; the current ARC expression finalizer invokes
this helper after restoring graph names and before compile/save. Rebuild entry
checks capability before duplicating any staging asset. These scripts contain no
layout algorithm; all coordinate calculations execute inside Monolith.

### 中文交接说明

本次已扩展 Monolith 原有 auto_layout，而非新增 ARC 专用排版器。独立整理和导入收尾
共用该接口。完整原生建图迁移仍待完成：当前导入入口仍复制既有 staging 蓝图；
ARCGenericAnimBlueprintReconstructor.cpp 尚未退出使用。必须完成从零建图、全部属性及
转换规则覆盖验证后，才能删除旧实现。上述状态不能描述为“已全部迁移”。

## Updating this independent library

Before rebasing, retain this document and the regression test. Reconcile upstream
changes in auto_layout registration, graph resolution, layering and transactions.
Keep new parameters additive. If upstream gains equivalent animation layout,
replace this patch with that implementation only after the regression passes.

Existing uncommitted Blueprint action/Pin/Select fixes and Core/Index settings at
baseline are user changes, not part of this layout patch. Preserve them when merging.
No upstream push or commit is performed by this change.
