#if WITH_DEV_AUTOMATION_TESTS
#include "../MonolithPIEActions.h"
#include "Misc/AutomationTest.h"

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
	return true;
}
#endif
