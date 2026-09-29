// Copyright tumourlove. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#include "MonolithBlueprintNodeActions.h"
#include "MonolithToolRegistry.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace MonolithSelectNodeActionsTest
{
	static TSharedPtr<FJsonObject> FindPin(const TSharedPtr<FJsonObject>& Result, const FString& Name)
	{
		if (!Result.IsValid())
		{
			return nullptr;
		}
		for (const TSharedPtr<FJsonValue>& Value : Result->GetArrayField(TEXT("pins")))
		{
			const TSharedPtr<FJsonObject> Pin = Value->AsObject();
			if (Pin.IsValid() && Pin->GetStringField(TEXT("name")) == Name)
			{
				return Pin;
			}
		}
		return nullptr;
	}

	static int32 CountOptionPins(const TSharedPtr<FJsonObject>& Result)
	{
		int32 Count = 0;
		if (!Result.IsValid())
		{
			return Count;
		}
		for (const TSharedPtr<FJsonValue>& Value : Result->GetArrayField(TEXT("pins")))
		{
			const TSharedPtr<FJsonObject> Pin = Value->AsObject();
			if (Pin.IsValid() && Pin->GetStringField(TEXT("name")).StartsWith(TEXT("Option ")))
			{
				++Count;
			}
		}
		return Count;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMonolithSelectResolveTypedIntTest,
	"Monolith.Blueprint.Select.ResolveTypedInt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithSelectResolveTypedIntTest::RunTest(const FString& /*Parameters*/)
{
	using namespace MonolithSelectNodeActionsTest;

	TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
	Params->SetStringField(TEXT("node_type"), TEXT("Select"));
	Params->SetStringField(TEXT("index_type"), TEXT("int"));
	Params->SetStringField(TEXT("result_type"), TEXT("float"));
	Params->SetNumberField(TEXT("num_options"), 14);

	const FMonolithActionResult Action = FMonolithBlueprintNodeActions::HandleResolveNode(Params);
	if (!TestTrue(*FString::Printf(TEXT("resolve_node succeeds: %s"), *Action.ErrorMessage), Action.bSuccess))
	{
		return false;
	}
	TestEqual(TEXT("Resolved Select node class"),
		Action.Result->GetStringField(TEXT("resolved_class")), FString(TEXT("K2Node_Select")));
	TestEqual(TEXT("Select exposes all requested options"), CountOptionPins(Action.Result), 14);

	const TSharedPtr<FJsonObject> IndexPin = FindPin(Action.Result, TEXT("Index"));
	const TSharedPtr<FJsonObject> ReturnPin = FindPin(Action.Result, TEXT("ReturnValue"));
	if (TestTrue(TEXT("Index pin is present"), IndexPin.IsValid()))
	{
		TestEqual(TEXT("Index pin is int"), IndexPin->GetStringField(TEXT("type")), FString(TEXT("int")));
	}
	if (TestTrue(TEXT("Return pin is present"), ReturnPin.IsValid()))
	{
		TestEqual(TEXT("Return pin is float"), ReturnPin->GetStringField(TEXT("type")), FString(TEXT("float")));
	}
	const TSharedPtr<FJsonObject> LastOption = FindPin(Action.Result, TEXT("Option 13"));
	if (TestTrue(TEXT("Last option pin is present"), LastOption.IsValid()))
	{
		TestEqual(TEXT("Option pin inherits result type"), LastOption->GetStringField(TEXT("type")), FString(TEXT("float")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMonolithSelectResolveEnumTest,
	"Monolith.Blueprint.Select.ResolveEnum",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithSelectResolveEnumTest::RunTest(const FString& /*Parameters*/)
{
	using namespace MonolithSelectNodeActionsTest;

	TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
	Params->SetStringField(TEXT("node_type"), TEXT("Select"));
	Params->SetStringField(TEXT("enum_type"), TEXT("/Script/Engine.ECollisionChannel"));
	Params->SetStringField(TEXT("result_type"), TEXT("int"));

	const FMonolithActionResult Action = FMonolithBlueprintNodeActions::HandleResolveNode(Params);
	if (!TestTrue(*FString::Printf(TEXT("enum Select resolves: %s"), *Action.ErrorMessage), Action.bSuccess))
	{
		return false;
	}
	const TSharedPtr<FJsonObject> IndexPin = FindPin(Action.Result, TEXT("Index"));
	const TSharedPtr<FJsonObject> ReturnPin = FindPin(Action.Result, TEXT("ReturnValue"));
	if (TestTrue(TEXT("Enum index pin is present"), IndexPin.IsValid()))
	{
		TestTrue(TEXT("Enum index identifies ECollisionChannel"),
			IndexPin->GetStringField(TEXT("type")).Contains(TEXT("ECollisionChannel")));
	}
	if (TestTrue(TEXT("Enum Select return pin is present"), ReturnPin.IsValid()))
	{
		TestEqual(TEXT("Enum Select return type"), ReturnPin->GetStringField(TEXT("type")), FString(TEXT("int")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
