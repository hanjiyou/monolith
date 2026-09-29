# Monolith consumer/state layout revision — 2026-09-05

Status: implemented and shown in the editor; awaiting user visual acceptance. Not a completed migration of the ARC editor reconstructor.

## Independent-library changes

`Source/MonolithBlueprint/Private/MonolithBlueprintLayoutActions.cpp`:

- Include connected hidden output Pins in dependency construction. Hidden presentation is not absence of a connection.
- Schedule pure feeder nodes as late as possible before their earliest consumer. Preserve shared nodes and all actual connections. Execution-Pin nodes retain their initial layer.
- Bound vertical alignment by the following node, avoiding the old downward cascade across columns.
- Recognize UE AnimationStateMachineGraph through its class hierarchy (no ARC graph/asset names). Place state/entry nodes using breadth-first hop distance; transition nodes are edge widgets positioned between endpoints, with offsets for parallel edges. Disconnected states remain included. This is not semantic state grouping or full edge routing.
- Add `blueprint.open_graph`: required `asset_path`, and `graph_name` or `graph_path`. Ambiguous short names fail. Opens/focuses a graph without changing its contents, via UE's editor API.

`Source/MonolithBlueprint/Private/Tests/MonolithGraphLayoutTest.cpp`:

- Added `Monolith.Blueprint.Layout.ConsumerAndHiddenPins`, covering late placement, hidden output connectivity and repeated application.
- Existing PureGraphAndCycle regression retained.

Existing `auto_layout` callers and import integration automatically use these changes when selecting the built-in formatter. No changes to ARC runtime semantics or game-specific construction were made in this revision.

## Verification

Build: ModuleWithSuffix=MonolithBlueprint,9052 succeeded. Deployed standard DLL SHA256:
`9E66243D19C7078C893EDF5C229CD2C06C0D5DF8EEED10A338165587F54D1F80`.
Previous DLL backup: `Binaries/Win64/UnrealEditor-MonolithBlueprint.pre-consumer-20260905.dll.bak`.

Both automation tests were discovered and passed in the actual ARCProject editor (`ConsumerBlueprintEditor.log`). The isolated commandlet attempt failed during startup because Zen/DDC was unavailable under sandbox execution; it did not execute tests and is not counted as a pass.

Real asset duplicate: `/Game/Developers/MonolithLayoutTests/ABP_Gadgets_Layout_20260905`.
210 graphs processed; 867 nodes repositioned in this revision; immediate repeat repositioned zero, before opening the graph widgets. Slate may subsequently place transition edge widgets itself; this number is not a guarantee about editor-driven coordinate changes.

| Coordinate metric | Previous | Revised |
| --- | ---: | ---: |
| GadgetUse Y span | 7358 | 3334 |
| GadgetUse largest X column, node count | 31 | 20 |
| GadgetUse X span | 3800 | 3800 |
| GadgetUse_SM Y span | 3192 | 900 |
| GadgetUse_SM X span | 760 | 2100 |

Spans measure node positions, not measured widget bounds. The state graph intentionally trades width for reduced height.

67 uniquely named graphs have identical exported structure, visible Pin defaults and connections before/after. Duplicate-name graphs, hidden Pin contents and all native reflected properties are not fully covered by this comparison. Compilation stayed at zero errors and the same one pre-existing Snaphook transition warning. The original ABP_Gadgets file SHA256 stayed `DE3F6244C9586CFAA9E12D8C829DEA7AA2C943245316AA3B87944099B5F0A926`.

Evidence in `E:/Learn/YouXiBreak/CodexTmp/MonolithAnimLayout_20260905/`: Consumer-before.json, Consumer-after.json, Consumer-apply.json, Consumer-repeat.json, Consumer-summary.json, ConsumerBlueprintEditor.log. The saved test duplicate was opened using open_graph for GadgetUse and GadgetUse_SM. Actual UI checks are captured in Consumer-GadgetUse-editor.png and Consumer-StateMachine-editor.png.

## Remaining visual limitations / acceptance

GadgetUse still has dense parameter connections; shared input wires can span several rows. Node sizes remain estimates and no obstacle-avoiding wire router is implemented. State-machine cross/return transitions remain visible and can cross. No claim of zero overlaps, zero crossings, or final readability acceptance is made. User confirmation is required before considering the layout satisfactory or applying it to the original asset.

When updating Monolith upstream, preserve both layout tests, hidden-Pin connectivity and exact-path open_graph behavior. Run these real-asset checks again; neither a successful compile nor reduced coordinate span substitutes for user acceptance.
