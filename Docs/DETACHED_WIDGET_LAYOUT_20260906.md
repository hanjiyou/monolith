# Detached node widget measurement

Change: `blueprint.auto_layout(size_source="widget")` constructs a temporary `SGraphEditor` bound to the existing graph and measures its real `SGraphNode` widgets at 1:1. It no longer opens a Blueprint asset editor or animation preview just to measure nodes.

Reason: ARCProject's ABP_Gadgets repeatedly stopped responding while opening its animation preview, including after an explicit compile. This does not establish the underlying runtime deadlock cause. Layout must not depend on executing the animation graph or instantiating linked animation instances.

Preserved contracts: exact graph identities, real Slate desired sizes, failure if any widget is unavailable, dry-run positions unchanged, existing consumer-relative placement, and no fallback to estimated widths. Temporary widgets are released when the measurement call ends. API default remains estimated; UEImport explicitly requests widget.

Files: MonolithBlueprintLayoutActions.cpp and Tests/MonolithGraphLayoutTest.cpp. New regression: Monolith.Blueprint.Layout.DetachedWidgetMeasurement checks measured dimensions, unchanged dry-run positions, and absence of an asset editor instance. Earlier local modifications in this independent repository are preserved.

Integration: UEImport compiles before layout and optionally opens a review editor using job `open_editor=true`; batch execution defaults to not opening previews. Save results are persisted before optional review opening. This is reusable and contains no ARC-specific behavior.

Verification results are tracked in E:/Learn/YouXiBreak/CodexTmp/ARCAnimResume_20260906/STATUS.md. Source compilation alone is not evidence that the real-asset measurements passed.

Verified in editor PID 35932: all three Monolith.Blueprint.Layout tests passed, including the new detached-widget regression. Real ABP_Gadgets dry-run measured all 210 graphs in about six seconds without an asset preview; subsequent reimport/layout saved with zero compile errors and warnings. The long SecondaryAction PropertyAccess widget still measured 542 x 52, with its consumer starting at X=672 after the feeder at X=50 (80-unit horizontal gap).

UEImport also reuses the pre-existing batch_execute export_graph branch for chunked read-only snapshots (64 graphs per request, compile_on_complete=false). No additional Monolith write operation or export schema change was introduced. A three-graph comparison matched single exports exactly; dirty-package count did not change during that comparison.
