# Real ABP_Gadgets layout test — 2026-09-05

## Result: structural smoke test passed; visual acceptance still pending

Tested with ARCProject Editor PID 11972, Monolith port 17777 and the deployed layout DLL.
Source: `/Game/Pioneer/Characters/Avatar/ABP_Gadgets`.
Test duplicate: `/Game/Developers/MonolithLayoutTests/ABP_Gadgets_Layout_20260905`.

- Recursively processed 210 graphs; first apply repositioned 1380 nodes; second apply repositioned zero.
- Exported and compared 67 uniquely named graphs, ignoring coordinates and comment dimensions. No differences in the exported structure, visible Pin defaults or connections.
- Compilation before and after: zero errors, one identical pre-existing warning: Snaphook to FromSnaphook has an unconnected Can Enter Transition.
- Original uasset SHA256 before/after unchanged: `DE3F6244C9586CFAA9E12D8C829DEA7AA2C943245316AA3B87944099B5F0A926`.
- GadgetUse: 93 nodes, 109 exported connections, positions span X=50..3850 and reach Y=7408. GadgetUse_SM: 46 nodes, 61 exported connections, X=50..810 and Y up to 3242. These numbers are coordinate extents, not measured Slate bounds or proof of readability.

## Evidence and limitations

See Real-before.json, Real-after.json, Real-apply.json, Real-repeat.json, Real-compile-before.json, Real-compile-after.json and Real-summary.json in this directory.
The first recorded run supplied an unsupported `algorithm` argument. The server warned and ignored it; all_graphs explicitly uses the built-in formatter. The reusable script now uses the documented `formatter=monolith` argument. Recorded first-run artifacts are preserved, not rewritten as a new first run.

Export comparison cannot resolve duplicate short names (including 83 Transition graphs), and does not include hidden Pins or every native reflected property. All 210 graphs were laid out, but only 67 uniquely named graphs received this export comparison. No actual UE graph screenshot has been captured; this is not visual approval or proof of complete semantic preservation.

## Next implementation gates

1. Extend generic Monolith graph inspection/export to accept exact graph_path and reject ambiguous names; include hidden Pins and a full property snapshot for invariant tests.
2. Inspect actual graph rendering, then improve generic consumer-grouped parameter layout and state-machine-specific arrangement. The large GadgetUse vertical extent shows why topological layering alone is insufficient.
3. Re-run invariants, compile, idempotence and visual acceptance. Do not apply the result to the original asset until accepted.

The legacy ARC editor reconstructor has not yet been fully migrated to Monolith. This test does not establish ARC original runtime semantics.
