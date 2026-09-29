# Monolith measured node sizes — 2026-09-05

Status: implemented; user visual acceptance required. This revision addresses long PropertyAccess node labels overlapping downstream nodes without renaming/truncating the labels.

## Library changes

- `MonolithBlueprintLayoutActions.cpp`: additive `auto_layout.size_source` = `estimated` (API default, suitable for headless tests) or `widget` (interactive editor required).
- Widget mode obtains the real Blueprint graph editor through `GetIBlueprintEditorForObject` and `OpenGraphAndBringToFront`. It populates missing graph widgets, measures each actual SGraphNode via a Slate layout prepass at graph zoom 1.0, and restores the previous view/zoom. Desired widths/heights are rounded upward to graph-space units. These are Slate layout sizes, not screenshot pixels or cached UEdGraphNode.NodeWidth values.
- Missing/non-finite/non-positive sizes stop the operation before coordinate application; no silent fallback to estimates. Caller can retry after the graph has rendered. Existing all_graphs preflight measures every graph before applying positions.
- Both dry-run and apply return `node_sizes` (node name, width, height, original_x, original_y) and `size_source` for nonempty graphs. Dry-run may open editor UI but does not apply node positions.
- Existing layout uses widest measured node plus 80 units for column separation, and measured heights for vertical spacing. No variable/PropertyAccess name or Pin is modified.
- Build dependencies: GraphEditor, Slate, SlateCore.

## Consumers

`AssetPipeline/UEImport/AnimBlueprint.Monolith.Common.ps1` and `Format-AnimBlueprint.ps1` now default to widget measurement and expose `-SizeSource estimated` as an explicit option. The capability gate requires size_source support. Existing import-finalization calls use this helper and therefore opt into measurement; no competing ARC-only editor implementation was added.

Widget mode needs an interactive editor and opens graph tabs, including during previews. Full recursive measurement is slower than headless estimates, can leave many graph tabs open, and temporarily occupies the game thread. Commandlet workflows must explicitly choose estimated mode; they must not claim measured overlap guarantees. Prefer a graph_path selector for interactive corrections.

An attempted 9054 enhancement to close temporary graph tabs and offer close_other_graphs timed out while reopening/cleaning the test editor. Reopening also timed out after restoring 9053; remembered document restoration is suspected, not conclusively proved. Both automatic cleanup changes were removed. Automatic tab cleanup is NOT shipped or accepted. No new graph-layout changes from that failed attempt were required; the previously saved test result was retained.

9055 adds explicit `open_graph.reset_document_history=true`: replaces the Blueprint's remembered document list with the requested graph before opening. It changes UI history only and defaults to false. This recovery option must not be confused with deleting graphs or automatic temporary-tab cleanup.

Recovery succeeded with this option on the test duplicate: SecondaryAction opened in about three seconds and the actual editor view shows the three separated nodes. 9055 remeasurement returned the same 542×52 / 210×78 / 182×70 sizes, zero overlaps, zero repeated moves, unchanged exported visible-Pin semantics, and no new compile errors. See WidgetFinal-SecondaryAction-*.json, WidgetReviewEditor.log, and Widget-SecondaryAction-final.jpg. The original asset was never targeted by history reset or layout writes.

## Direct evidence: SecondaryAction

Test asset: `/Game/Developers/MonolithLayoutTests/ABP_Gadgets_Layout_20260905`.

| Node | Measured width × height | X before | X after |
| --- | --- | ---: | ---: |
| K2Node_PropertyAccess_0 | 542 × 52 | 50 | 50 |
| AnimGraphNode_SequencePlayer_0 | 210 × 78 | 430 | 672 |
| AnimGraphNode_StateResult_0 | 182 × 70 | 810 | 1022 |

The long PropertyAccess node ends at X=592; the sequence player begins at X=672, leaving an 80-unit gap. Before: one intersecting pair of measured rectangles. After: zero. All three remain at Y=50. Repeated application moved zero nodes. Dry-run export unchanged; exported visible Pins/defaults/connections unchanged after application.

Evidence: `Widget-SecondaryAction-{before,measured,apply,after,post,repeat,summary}.json` and `Test-WidgetLayout.ps1` under `E:/Learn/YouXiBreak/CodexTmp/MonolithAnimLayout_20260905`.

## Limits

Desired widget sizes depend on the current editor settings and expanded content. Rerun measurement after those change. Comments and state-transition edge widgets have special layout semantics; not every apparent intersection is an error. This is not a general wire obstacle router, and no claim of zero wire crossings is made. Full native property/hidden-Pin invariance is not established by visible-Pin export comparison alone.

Build suffixes 9053 and 9055 succeeded; 9055 is the current candidate and preserves the 9053 measurement/layout code. The 9054 cleanup experiment was reverted as noted above. Previous pre-measurement DLL is retained as `Binaries/Win64/UnrealEditor-MonolithBlueprint.pre-widget-20260905.dll.bak`. Preserve the size_source API, measurement error behavior and real-asset tests when updating upstream Monolith. Final acceptance belongs to the user; original ABP_Gadgets is not the test target.

## Recursive verification

WidgetAll-*.json records the 9053 recursive test: 210 graphs, 1172 moved nodes, immediate repeat moved zero. The 67 uniquely named graph exports were identical apart from layout fields; compilation before/after had zero errors and the same one pre-existing warning. Original asset file hash unchanged. Both existing automation regressions passed in WidgetBlueprintEditor.log. A full apply took about 85 seconds in this run, so this is not an interactive-speed incremental formatter yet.
