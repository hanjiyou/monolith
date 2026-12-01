# Optional animation graph fixture

Only use the owned independent PIEHarness Editor. The basic native fixture verifies
animation variables but has no AnimClassInterface. This optional reference-pose graph
verifies actual sequence-player/state-machine/cache readback, including under NullRHI.
It does not demonstrate animation quality or rendered correctness.

With PIE stopped, execute `CreateFixtureSequence.py` through the identity-checked
Editor Python endpoint. Discover the loaded schemas before these authoring calls:

1. `animation.create_anim_blueprint`: asset `/Game/MonolithPIEValidation/ABP_Fixture`,
   skeleton `/Engine/EngineMeshes/SkeletalCube_Skeleton`, parent `HarnessAnimInstance`.
2. `animation.build_state_machine`: `FixtureMachine`, entry `FixtureActive`, with
   one state using `/Game/MonolithPIEValidation/A_Fixture`.
3. `blueprint.get_graph_data` for `AnimGraph`: identify the actual state-machine and
   root node ids/pins. Do not assume a `_0` suffix.
4. `animation.connect_anim_graph_pins`: machine `Pose` to root `Result`, compile true.
   Check `get_anim_graph_output_connection` and `blueprint.compile_blueprint`; save
   this owned ABP only. It must have no compile errors.

Start the authorized PIE, discover exact targets, then assign the generated fixture
class to the one skeletal component on each explicitly selected HarnessCharacter.
Resolve each Pawn by its full returned path and reject missing/ambiguous components.
This assignment is fixture setup; gameplay still uses managed `PC::InputKey` steps.

Use the harness profile, optionally requesting bone `Bone01` and deliberately missing
bone/socket names. Run `move-and-stop.json`. Check real asset path and changing player
time, positive cached weight, `FixtureMachine/FixtureActive` state and weight, native
speed/update variables, and explicit unavailable status for missing names. Keep the
cache freshness labels. Cancel/close each session, drain evidence and stop owned PIE.

For same-process networking, launch only this independent project with separate
process-local `-ini:EditorPerProjectUserSettings:[/Script/UnrealEd.LevelEditorPlaySettings]:...`
arguments for `PlayNetMode=PIE_Client`, `PlayNumberOfClients=1`,
`RunUnderOneProcess=True`, `bLaunchSeparateServer=False`, and an unused `ServerPort`.
This starts a local client plus an in-process dedicated-server world. Verify actual
roles/topology; preserve the original project settings and never edit global config.
UE 5.8's play settings enum is not necessarily exposed to Python, and editor console
SET commands can be refused. A submitted command is not proof that topology changed.
