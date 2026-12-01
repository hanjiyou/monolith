"""Run via Editor Python only in the owned PIEHarness, before PIE.

Creates a one-second reference-pose animation for testing live player/time readback.
It is an observation fixture, not an animation-quality or visual-pose test.
"""
import json
import unreal

assert unreal.load_class(None, "/Script/PIEHarness.HarnessGameMode") is not None
assert unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_game_world() is None
asset_path = "/Game/MonolithPIEValidation/A_Fixture"
assert not unreal.EditorAssetLibrary.does_asset_exist(asset_path), "Preserve existing fixture assets"
factory = unreal.AnimSequenceFactory()
factory.set_editor_property("target_skeleton", unreal.load_asset("/Engine/EngineMeshes/SkeletalCube_Skeleton"))
sequence = unreal.AssetToolsHelpers.get_asset_tools().create_asset(
    "A_Fixture", "/Game/MonolithPIEValidation", unreal.AnimSequence, factory)
assert sequence is not None
controller = sequence.get_editor_property("controller")
controller.set_frame_rate(unreal.FrameRate(30, 1), False)
controller.set_number_of_frames(unreal.FrameNumber(30), False)
assert unreal.EditorAssetLibrary.save_loaded_asset(sequence)
print(json.dumps({"sequence":sequence.get_path_name(), "length":sequence.get_play_length()}))
