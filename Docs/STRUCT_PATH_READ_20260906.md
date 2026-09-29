# Monolith generic struct-path reader (2026-09-06)

## Independent library change

Source: Source/MonolithBlueprint/Private/MonolithBlueprintNodeActions.cpp.
New action: blueprint.add_struct_path_read.
Parameters: asset_path, graph_name (exact path or unique name), path (segment array), dry_run, position, node_comment.
Returns: can_author, writes_performed, leaf_owner, leaf_cpp_type; actual writes additionally return node_id, value_pin_name, created_nodes.

This is a generic self VariableGet plus compact BreakStruct chain. All segments are validated against the Blueprint skeleton and reflected struct fields before writes. Every field must be BlueprintVisible. Only ordinary struct traversal is supported; external object dereference, native-break structs, arrays and missing fields fail closed. Only the requested member output is exposed on each BreakStruct. Allocation/connection failure removes nodes created by that call.

No ARC names, source schema, runtime behavior assumptions or engine modifications are embedded in this action. It does not remove the PropertyAccess compiler restriction on AnimationBlendSpaceSampleGraph. It supplies a different standard K2 graph implementation.

## Common pipeline integration

AssetPipeline/UEImport/AnimBlueprint.ExpressionExecutor.Common.ps1 selects PropertyAccess or the struct reader using exact graph capability metadata, with dry-run path validation. Its direct-read group builder converts proven inherited copies to identity ASTs. Both existing-asset finalization and expression rebuilding use these helpers through Monolith; no new project-specific UE editor implementation was introduced.

The legacy ARC-named finalizer remains an existing orchestration entry point. It now invokes the generic helpers, not a second node authoring implementation. A full relocation of this older orchestration file is not claimed.

Native calls with unverified bodies can be explicitly declared unsupported in the game profile. The generic expression planner records native_function_body_unverified and retains typed, stable-hash internal proxies; it must not guess a function replacement just from its name.

## Validation

- Normal cold ARCProjectEditor build succeeded with the new Monolith action.
- Actual ABP_Aiming sample graphs compiled with the new struct chains: 0 errors, 0 warnings.
- Positive dry-run resolves a four-segment inherited struct path without writes.
- Missing member and object traversal negative dry-runs reject.
- All 119 exact consumer pins remain connected after reconstruction.
- 16 Python contract/policy unit tests passed.

Saved-asset reload results are recorded separately in Aiming-strict-verification-reload.json in the workspace evidence directory. Do not infer reload verification merely from a save or successful compile. No asset backup, commit or upstream push was requested or made.
