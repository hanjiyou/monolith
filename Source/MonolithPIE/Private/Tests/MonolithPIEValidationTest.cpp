#if WITH_DEV_AUTOMATION_TESTS
#include "../MonolithPIEActions.h"
#include "../MonolithPIEReflectionProvider.h"
#include "Misc/AutomationTest.h"
#include <limits>

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithPIEValidationTest, "Monolith.PIE.Validation.RejectBeforeLiveInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithPIEValidationTest::RunTest(const FString&)
{
	auto Params = MakeShared<FJsonObject>();
	Params->SetStringField(TEXT("schema"), TEXT("unknown.v99"));
	TestEqual(TEXT("unknown schema rejected before session lookup"), FMonolithPIEActions::Run(Params).ErrorCode, -32602);
	Params->SetStringField(TEXT("schema"), TEXT("monolith.pie.scenario.v1"));
	auto Release = MakeShared<FJsonObject>(); Release->SetStringField(TEXT("op"), TEXT("key_up")); Release->SetStringField(TEXT("key"), TEXT("W"));
	TArray<TSharedPtr<FJsonValue>> Steps{MakeShared<FJsonValueObject>(Release)};
	Params->SetArrayField(TEXT("steps"), Steps);
	const auto Unowned = FMonolithPIEActions::Run(Params);
	TestEqual(TEXT("unowned release rejected before any input"), Unowned.ErrorCode, -32602);
	TestTrue(TEXT("reason distinguishes ownership"), Unowned.ErrorMessage.Contains(TEXT("only a key pressed")));
	auto Wait = MakeShared<FJsonObject>(); Wait->SetStringField(TEXT("op"), TEXT("wait")); Wait->SetBoolField(TEXT("game_seconds"), true);
	Steps = {MakeShared<FJsonValueObject>(Wait)}; Params->SetArrayField(TEXT("steps"), Steps);
	TestEqual(TEXT("boolean is not coerced into wait duration"), FMonolithPIEActions::Run(Params).ErrorCode, -32602);
	Wait->SetNumberField(TEXT("game_seconds"), 0.1); Wait->SetStringField(TEXT("unexpected"), TEXT("ignored?"));
	TestTrue(TEXT("unknown step fields rejected"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("unknown field")));
	auto Poll = MakeShared<FJsonObject>(); Poll->SetNumberField(TEXT("after_sequence"), -1);
	TestEqual(TEXT("negative evidence cursor rejected"), FMonolithPIEActions::Poll(Poll).ErrorCode, -32602);
	auto FirstDown = MakeShared<FJsonObject>(); FirstDown->SetStringField(TEXT("op"), TEXT("key_down")); FirstDown->SetStringField(TEXT("key"), TEXT("W"));
	auto AliasDown = MakeShared<FJsonObject>(); AliasDown->SetStringField(TEXT("op"), TEXT("key_down")); AliasDown->SetStringField(TEXT("key"), TEXT("w"));
	Params->SetArrayField(TEXT("steps"), {MakeShared<FJsonValueObject>(FirstDown), MakeShared<FJsonValueObject>(AliasDown)});
	TestTrue(TEXT("case alias cannot bypass owned-key ledger"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("already held")));
	FirstDown->RemoveField(TEXT("key")); FirstDown->SetStringField(TEXT("binding"), TEXT("forward"));
	Params->SetArrayField(TEXT("steps"), {MakeShared<FJsonValueObject>(FirstDown)});
	TestTrue(TEXT("missing symbolic binding rejected"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("resolve exactly")));
	auto Bindings = MakeShared<FJsonObject>(); Bindings->SetStringField(TEXT("forward"), TEXT("W")); Params->SetObjectField(TEXT("bindings"), Bindings);
	TestTrue(TEXT("resolved plan reaches session validation without touching input"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("unknown session")));
	auto Until = MakeShared<FJsonObject>(); Until->SetStringField(TEXT("op"), TEXT("wait_until")); Until->SetStringField(TEXT("path"), TEXT("/endpoints/0/velocity/x"));
	Until->SetStringField(TEXT("compare"), TEXT("gt")); Until->SetBoolField(TEXT("value"), true);
	Params->SetArrayField(TEXT("steps"), {MakeShared<FJsonValueObject>(Until)});
	TestTrue(TEXT("ordered boolean condition rejected"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("scalar comparison")));
	Until->SetNumberField(TEXT("value"), 100);
	TestTrue(TEXT("numeric condition validates before absent session"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("unknown session")));
	auto Face = MakeShared<FJsonObject>();
	Face->SetStringField(TEXT("op"), TEXT("face_yaw"));
	Face->SetNumberField(TEXT("target_yaw"), 181);
	Params->SetArrayField(TEXT("steps"), {MakeShared<FJsonValueObject>(Face)});
	TestTrue(TEXT("face_yaw requires a game timeout"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("timeout_game_seconds")));
	Face->SetNumberField(TEXT("timeout_game_seconds"), 5);
	TestTrue(TEXT("mouse mapping required before a session lookup"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("mouse_x")));
	Bindings->SetStringField(TEXT("mouse_x"), TEXT("MouseX"));
	Face->SetNumberField(TEXT("tolerance_deg"), 0);
	TestEqual(TEXT("zero yaw tolerance rejected"), FMonolithPIEActions::Run(Params).ErrorCode, -32602);
	Face->RemoveField(TEXT("tolerance_deg"));
	Face->SetNumberField(TEXT("yaw_gain"), 0);
	TestTrue(TEXT("zero sensitivity is rejected"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("yaw_gain")));
	Face->SetNumberField(TEXT("yaw_gain"), -0.5);
	Face->SetNumberField(TEXT("target_yaw"), std::numeric_limits<double>::infinity());
	TestTrue(TEXT("nonfinite yaw rejected"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("finite target_yaw")));
	Face->SetNumberField(TEXT("target_yaw"), -181);
	TestTrue(TEXT("signed sensitivity is allowed"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("unknown session")));
	auto Move = MakeShared<FJsonObject>();
	Move->SetStringField(TEXT("op"), TEXT("move_to"));
	Move->SetNumberField(TEXT("timeout_game_seconds"), 5);
	auto Location = MakeShared<FJsonObject>(); Location->SetNumberField(TEXT("x"), 10);
	Move->SetObjectField(TEXT("target_location"), Location);
	Params->SetArrayField(TEXT("steps"), {MakeShared<FJsonValueObject>(Move)});
	TestTrue(TEXT("move requires XY"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("target_location")));
	Location->SetNumberField(TEXT("y"), 20); Location->SetNumberField(TEXT("z"), 30);
	Move->SetBoolField(TEXT("allow_strafe"), true);
	TestTrue(TEXT("strafe needs four bindings"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("backward")));
	Bindings->SetStringField(TEXT("backward"), TEXT("S")); Bindings->SetStringField(TEXT("left"), TEXT("A"));
	Bindings->SetStringField(TEXT("right"), TEXT("a"));
	TestTrue(TEXT("aliased movement key rejected"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("distinct digital binding")));
	Bindings->SetStringField(TEXT("right"), TEXT("D"));
	Params->SetArrayField(TEXT("steps"), {MakeShared<FJsonValueObject>(FirstDown), MakeShared<FJsonValueObject>(Move)});
	TestTrue(TEXT("navigation cannot borrow an already-held key"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("unheld")));
	Params->SetArrayField(TEXT("steps"), {MakeShared<FJsonValueObject>(Move)});
	Move->SetNumberField(TEXT("allow_strafe"), 1);
	TestTrue(TEXT("number is not a strafe bool"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("must be a bool")));
	Move->SetBoolField(TEXT("allow_strafe"), true);
	Move->SetNumberField(TEXT("final_yaw"), 180);
	TestTrue(TEXT("valid move reaches session validation without input"), FMonolithPIEActions::Run(Params).ErrorMessage.Contains(TEXT("unknown session")));
	FMonolithPIEReflectionProvider Reflection; FString Error;
	auto Options = MakeShared<FJsonObject>();
	TestFalse(TEXT("reflection rejects unconfigured probes"), Reflection.ValidateOptions(Options, Error));
	auto Probe = MakeShared<FJsonObject>(); Probe->SetStringField(TEXT("name"), TEXT("fixture")); Probe->SetStringField(TEXT("target"), TEXT("component"));
	Options->SetArrayField(TEXT("probes"), {MakeShared<FJsonValueObject>(Probe)});
	TestFalse(TEXT("component must have a selector"), Reflection.ValidateOptions(Options, Error));
	Probe->SetStringField(TEXT("component_name"), TEXT("CharacterMovement"));
	TestTrue(TEXT("explicit component selection is valid"), Reflection.ValidateOptions(Options, Error));
	Probe->SetBoolField(TEXT("mutate"), true);
	TestFalse(TEXT("unknown probe options are rejected"), Reflection.ValidateOptions(Options, Error));
	return true;
}
#endif
