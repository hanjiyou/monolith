#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "MonolithBlueprintInternal.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithGraphIdentityTest,
    "Monolith.Blueprint.Graphs.ExactIdentity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithGraphIdentityTest::RunTest(const FString& Parameters)
{
    UBlueprint* BP = NewObject<UBlueprint>();
    UEdGraph* A = NewObject<UEdGraph>(BP, TEXT("ParentA"));
    UEdGraph* B = NewObject<UEdGraph>(BP, TEXT("ParentB"));
    BP->FunctionGraphs.Add(A);
    BP->FunctionGraphs.Add(B);
    UEdGraph* First = NewObject<UEdGraph>(A, TEXT("Sample"));
    UEdGraph* Second = NewObject<UEdGraph>(B, TEXT("Sample"));
    A->SubGraphs.Add(First);
    B->SubGraphs.Add(Second);
    TestNull(TEXT("Ambiguous short name rejected"), MonolithBlueprintInternal::FindGraphByName(BP, TEXT("Sample")));
    TestEqual(TEXT("First exact path"), MonolithBlueprintInternal::FindGraphByName(BP, First->GetPathName()), First);
    TestEqual(TEXT("Second exact path"), MonolithBlueprintInternal::FindGraphByName(BP, Second->GetPathName()), Second);
    TestFalse(TEXT("A display name Sample does not imply a restricted graph"), MonolithBlueprintInternal::IsBlendSpaceSampleGraph(First));
    TestEqual(TEXT("Unique short name remains supported"), MonolithBlueprintInternal::FindGraphByName(BP, TEXT("ParentA")), A);
    return true;
}
#endif
