// Copyright tumourlove. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#include "MonolithBlueprintInternal.h"

#include "EdGraph/EdGraphNode.h"
#include "EdGraphSchema_K2.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMonolithArrayPinResolutionTest,
	"Monolith.Blueprint.Pins.ResolveReflectedArrayElement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithArrayPinResolutionTest::RunTest(const FString& /*Parameters*/)
{
	UEdGraphNode* Node = NewObject<UEdGraphNode>();
	UEdGraphPin* ExpandedPin = Node->CreatePin(
		EGPD_Input,
		UEdGraphSchema_K2::PC_Real,
		UEdGraphSchema_K2::PC_Float,
		TEXT("Weight_3"));

	TestNotNull(TEXT("Expanded array pin was created"), ExpandedPin);
	TestEqual(
		TEXT("Reflected array target resolves to expanded UE pin"),
		MonolithBlueprintInternal::FindPinOnNode(Node, TEXT("Weight[3]"), EGPD_Input),
		ExpandedPin);
	TestNull(
		TEXT("Wrong array index fails instead of silently selecting another pin"),
		MonolithBlueprintInternal::FindPinOnNode(Node, TEXT("Weight[4]"), EGPD_Input));
	TestNull(
		TEXT("Malformed negative index fails"),
		MonolithBlueprintInternal::FindPinOnNode(Node, TEXT("Weight[-1]"), EGPD_Input));
	TestNull(
		TEXT("Direction mismatch fails"),
		MonolithBlueprintInternal::FindPinOnNode(Node, TEXT("Weight[3]"), EGPD_Output));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
