#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "MonolithBlueprintLayoutActions.h"
#include "Engine/Blueprint.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_VariableGet.h"
#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithPureGraphLayoutTest,
    "Monolith.Blueprint.Layout.PureGraphAndCycle",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithPureGraphLayoutTest::RunTest(const FString&)
{
    UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
    UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("LayoutTest"), RF_Transactional);
    Graph->Schema = UEdGraphSchema_K2::StaticClass();
    BP->UbergraphPages.Add(Graph);
    TArray<UEdGraphNode*> Nodes;
    for (int32 I = 0; I < 4; ++I)
    {
        UEdGraphNode* N = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
        N->CreateNewGuid();
        N->NodePosX = 900 - I * 50;
        N->NodePosY = 100;
        N->NodeWidth = I == 0 ? 650 : 300;
        N->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, TEXT("In"));
        N->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Boolean, TEXT("Out"));
        Graph->AddNode(N, false, false);
        Nodes.Add(N);
    }
    // Pure-data/Pose-shaped DAG with a shared feeder, no exec entry.
    Nodes[0]->Pins[1]->MakeLinkTo(Nodes[1]->Pins[0]);
    Nodes[0]->Pins[1]->MakeLinkTo(Nodes[2]->Pins[0]);
    Nodes[1]->Pins[1]->MakeLinkTo(Nodes[3]->Pins[0]);
    Nodes[2]->Pins[1]->MakeLinkTo(Nodes[3]->Pins[0]);
    auto P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("asset_path"), BP->GetPathName());
    P->SetStringField(TEXT("graph_path"), Graph->GetPathName());
    P->SetStringField(TEXT("formatter"), TEXT("monolith"));
    P->SetBoolField(TEXT("dry_run"), true);
    auto R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    if (!TestTrue(TEXT("Pure graph dry run succeeds"), R.bSuccess)) return false;
    TestEqual(TEXT("Three dependency columns"), R.Result->GetIntegerField(TEXT("layers")), 3);
    const auto& Positions = R.Result->GetArrayField(TEXT("positions"));
    const double X0 = Positions[0]->AsObject()->GetNumberField(TEXT("x"));
    const double X1 = Positions[1]->AsObject()->GetNumberField(TEXT("x"));
    TestTrue(TEXT("Wide feeder does not overlap next column"), X1 >= X0 + 650 + 80);
    TestEqual(TEXT("Dry run leaves original position"), Nodes[0]->NodePosX, 900);
    TestEqual(TEXT("Shared feeder remains shared"), Nodes[0]->Pins[1]->LinkedTo.Num(), 2);
    auto Repeat = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestTrue(TEXT("Repeated dry run succeeds"), Repeat.bSuccess);
    if (Repeat.bSuccess)
    {
        const auto& Again = Repeat.Result->GetArrayField(TEXT("positions"));
        for (int32 I = 0; I < Positions.Num(); ++I)
        {
            TestEqual(TEXT("Deterministic X"), Positions[I]->AsObject()->GetNumberField(TEXT("x")), Again[I]->AsObject()->GetNumberField(TEXT("x")));
            TestEqual(TEXT("Deterministic Y"), Positions[I]->AsObject()->GetNumberField(TEXT("y")), Again[I]->AsObject()->GetNumberField(TEXT("y")));
        }
    }
    P->SetBoolField(TEXT("dry_run"), false);
    R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestTrue(TEXT("Applying layout succeeds"), R.bSuccess);
    TestEqual(TEXT("Applying preserves shared feeder"), Nodes[0]->Pins[1]->LinkedTo.Num(), 2);
    TestTrue(TEXT("Apply respects dependency direction"), Nodes[0]->NodePosX < Nodes[1]->NodePosX && Nodes[1]->NodePosX < Nodes[3]->NodePosX);
    R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestTrue(TEXT("Second application succeeds"), R.bSuccess);
    if (R.bSuccess) TestEqual(TEXT("Repeated application is stable"), R.Result->GetIntegerField(TEXT("nodes_repositioned")), 0);
    P->SetBoolField(TEXT("dry_run"), true);
    Nodes[3]->Pins[1]->MakeLinkTo(Nodes[0]->Pins[0]);
    R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestTrue(TEXT("Cycle terminates without modifying real edges"), R.bSuccess);
    TestEqual(TEXT("Back edge preserved"), Nodes[3]->Pins[1]->LinkedTo.Num(), 1);
    UEdGraph* Other = NewObject<UEdGraph>(Nodes[0], TEXT("LayoutTest"));
    Graph->SubGraphs.Add(Other);
    P->RemoveField(TEXT("graph_path"));
    P->SetStringField(TEXT("graph_name"), TEXT("LayoutTest"));
    R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestFalse(TEXT("Ambiguous names fail closed"), R.bSuccess);
    P->RemoveField(TEXT("graph_name"));
    P->SetBoolField(TEXT("all_graphs"), true);
    R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestTrue(TEXT("All graphs resolve exact paths"), R.bSuccess);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithConsumerLayoutTest,
    "Monolith.Blueprint.Layout.ConsumerAndHiddenPins",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithConsumerLayoutTest::RunTest(const FString&)
{
    UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
    UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("ConsumerLayout"), RF_Transactional);
    Graph->Schema = UEdGraphSchema_K2::StaticClass();
    BP->UbergraphPages.Add(Graph);
    TArray<UEdGraphNode*> Nodes;
    for (int32 I = 0; I < 6; ++I)
    {
        UEdGraphNode* N = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
        N->CreateNewGuid();
        N->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, TEXT("In"));
        N->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Boolean, TEXT("Out"));
        Graph->AddNode(N, false, false);
        Nodes.Add(N);
    }
    // Long main path plus a short parameter chain into the same consumer.
    for (int32 I = 0; I < 3; ++I) Nodes[I]->Pins[1]->MakeLinkTo(Nodes[I + 1]->Pins[0]);
    Nodes[4]->Pins[1]->MakeLinkTo(Nodes[5]->Pins[0]);
    Nodes[5]->Pins[1]->MakeLinkTo(Nodes[3]->Pins[0]);
    Nodes[4]->Pins[1]->bHidden = true;
    auto P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("asset_path"), BP->GetPathName());
    P->SetStringField(TEXT("graph_path"), Graph->GetPathName());
    P->SetStringField(TEXT("formatter"), TEXT("monolith"));
    auto R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    if (!TestTrue(TEXT("Consumer layout succeeds"), R.bSuccess)) return false;
    TestEqual(TEXT("Short chain shifted toward its consumer"), Nodes[4]->NodePosX, Nodes[1]->NodePosX);
    TestEqual(TEXT("Direct parameter is one column before consumer"), Nodes[5]->NodePosX, Nodes[2]->NodePosX);
    TestTrue(TEXT("Hidden output dependency preserved in placement"), Nodes[4]->NodePosX < Nodes[5]->NodePosX);
    TestEqual(TEXT("Hidden output link preserved"), Nodes[4]->Pins[1]->LinkedTo.Num(), 1);
    R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    if (TestTrue(TEXT("Repeat succeeds"), R.bSuccess)) TestEqual(TEXT("Repeat stable"), R.Result->GetIntegerField(TEXT("nodes_repositioned")), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithStateTransitionLaneLayoutTest,
    "Monolith.Blueprint.Layout.StateTransitionLanes",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithStateTransitionLaneLayoutTest::RunTest(const FString&)
{
    UClass* GraphClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimationStateMachineGraph"));
    UClass* EntryClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimStateEntryNode"));
    UClass* StateClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimStateNode"));
    UClass* TransitionClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimStateTransitionNode"));
    if (!TestNotNull(TEXT("State machine graph class"), GraphClass)
        || !TestNotNull(TEXT("State entry class"), EntryClass)
        || !TestNotNull(TEXT("State class"), StateClass)
        || !TestNotNull(TEXT("Transition class"), TransitionClass)) return false;

    UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
    UEdGraph* Graph = NewObject<UEdGraph>(BP, GraphClass, TEXT("StateMachineLayout"), RF_Transactional);
    Graph->Schema = UEdGraphSchema_K2::StaticClass();
    BP->UbergraphPages.Add(Graph);
    auto AddNode = [&](UClass* Class, const TCHAR* Name)
    {
        UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, Class, FName(Name), RF_Transactional);
        Node->CreateNewGuid();
        Node->NodeWidth = 160;
        Node->NodeHeight = 60;
        Node->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, TEXT("In"));
        Node->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Boolean, TEXT("Out"));
        Graph->AddNode(Node, false, false);
        return Node;
    };
    UEdGraphNode* Entry = AddNode(EntryClass, TEXT("Entry"));
    UEdGraphNode* A = AddNode(StateClass, TEXT("StateA"));
    UEdGraphNode* B = AddNode(StateClass, TEXT("StateB"));
    UEdGraphNode* Forward = AddNode(TransitionClass, TEXT("ForwardTransition"));
    UEdGraphNode* Reverse = AddNode(TransitionClass, TEXT("ReverseTransition"));
    Entry->Pins[1]->MakeLinkTo(A->Pins[0]);
    A->Pins[1]->MakeLinkTo(Forward->Pins[0]);
    Forward->Pins[1]->MakeLinkTo(B->Pins[0]);
    B->Pins[1]->MakeLinkTo(Reverse->Pins[0]);
    Reverse->Pins[1]->MakeLinkTo(A->Pins[0]);

    auto Params = MakeShared<FJsonObject>();
    Params->SetStringField(TEXT("asset_path"), BP->GetPathName());
    Params->SetStringField(TEXT("graph_path"), Graph->GetPathName());
    Params->SetStringField(TEXT("formatter"), TEXT("monolith"));
    Params->SetBoolField(TEXT("dry_run"), true);
    auto Result = FMonolithBlueprintLayoutActions::HandleAutoLayout(Params);
    if (!TestTrue(TEXT("State machine dry run succeeds"), Result.bSuccess)) return false;
    TMap<FString, FVector2D> ByName;
    for (const TSharedPtr<FJsonValue>& Value : Result.Result->GetArrayField(TEXT("positions")))
    {
        const TSharedPtr<FJsonObject> Position = Value->AsObject();
        ByName.Add(Position->GetStringField(TEXT("node_name")), FVector2D(
            Position->GetNumberField(TEXT("x")), Position->GetNumberField(TEXT("y"))));
    }
    TestTrue(TEXT("Opposing transitions use different lanes"),
        ByName[Forward->GetName()].Y != ByName[Reverse->GetName()].Y);
    TestEqual(TEXT("Proposed layout has no overlaps"),
        Result.Result->GetIntegerField(TEXT("overlap_count")), 0);
	TestEqual(TEXT("State-machine strategy is reported"),
		Result.Result->GetStringField(TEXT("layout_strategy")), FString(TEXT("state_machine")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithDenseStateTransitionLayoutTest,
	"Monolith.Blueprint.Layout.DenseStateTransitions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithDenseStateTransitionLayoutTest::RunTest(const FString&)
{
	UClass* GraphClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimationStateMachineGraph"));
	UClass* EntryClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimStateEntryNode"));
	UClass* StateClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimStateNode"));
	UClass* TransitionClass = LoadObject<UClass>(nullptr, TEXT("/Script/AnimGraph.AnimStateTransitionNode"));
	if (!GraphClass || !EntryClass || !StateClass || !TransitionClass) return false;

	UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
	UEdGraph* Graph = NewObject<UEdGraph>(BP, GraphClass, TEXT("DenseStateMachineLayout"), RF_Transactional);
	Graph->Schema = UEdGraphSchema_K2::StaticClass();
	BP->UbergraphPages.Add(Graph);
	auto AddNode = [&](UClass* Class, const FName Name, int32 Width, int32 Height)
	{
		UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, Class, Name, RF_Transactional);
		Node->CreateNewGuid();
		Node->NodeWidth = Width;
		Node->NodeHeight = Height;
		Node->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, TEXT("In"));
		Node->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Boolean, TEXT("Out"));
		Graph->AddNode(Node, false, false);
		return Node;
	};
	UEdGraphNode* Entry = AddNode(EntryClass, TEXT("Entry"), 106, 54);
	UEdGraphNode* A = AddNode(StateClass, TEXT("StateA"), 180, 60);
	UEdGraphNode* B = AddNode(StateClass, TEXT("StateB"), 180, 60);
	Entry->Pins[1]->MakeLinkTo(A->Pins[0]);
	for (int32 I = 0; I < 24; ++I)
	{
		UEdGraphNode* Transition = AddNode(TransitionClass,
			FName(*FString::Printf(TEXT("Transition_%02d"), I)), 33, 33);
		A->Pins[1]->MakeLinkTo(Transition->Pins[0]);
		Transition->Pins[1]->MakeLinkTo(B->Pins[0]);
	}

	auto Params = MakeShared<FJsonObject>();
	Params->SetStringField(TEXT("asset_path"), BP->GetPathName());
	Params->SetStringField(TEXT("graph_path"), Graph->GetPathName());
	Params->SetStringField(TEXT("formatter"), TEXT("monolith"));
	Params->SetBoolField(TEXT("dry_run"), true);
	auto Result = FMonolithBlueprintLayoutActions::HandleAutoLayout(Params);
	if (!TestTrue(TEXT("Dense state-machine dry run succeeds"), Result.bSuccess)) return false;
	TestEqual(TEXT("Dense state-machine layout has no overlaps"),
		Result.Result->GetIntegerField(TEXT("overlap_count")), 0);
	TSet<FIntPoint> Positions;
	for (const TSharedPtr<FJsonValue>& Value : Result.Result->GetArrayField(TEXT("positions")))
	{
		const TSharedPtr<FJsonObject> Position = Value->AsObject();
		Positions.Add(FIntPoint(
			Position->GetIntegerField(TEXT("x")), Position->GetIntegerField(TEXT("y"))));
	}
	TestEqual(TEXT("Every dense state-machine node has a unique position"), Positions.Num(), 27);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithDetachedWidgetLayoutTest,
    "Monolith.Blueprint.Layout.DetachedWidgetMeasurement",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithDetachedWidgetLayoutTest::RunTest(const FString&)
{
    UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
    UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("DetachedWidgetTest"), RF_Transactional);
    Graph->Schema = UEdGraphSchema_K2::StaticClass();
    BP->UbergraphPages.Add(Graph);
    UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, NAME_None, RF_Transactional);
    Node->CreateNewGuid();
    Node->NodePosX = 123;
    Node->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, TEXT("LongParameterNameForWidgetMeasurement"));
    Graph->AddNode(Node, false, false);
    auto Params = MakeShared<FJsonObject>();
    Params->SetStringField(TEXT("asset_path"), BP->GetPathName());
    Params->SetStringField(TEXT("graph_path"), Graph->GetPathName());
    Params->SetStringField(TEXT("formatter"), TEXT("monolith"));
    Params->SetStringField(TEXT("size_source"), TEXT("widget"));
    Params->SetBoolField(TEXT("dry_run"), true);
    auto Result = FMonolithBlueprintLayoutActions::HandleAutoLayout(Params);
    if (!TestTrue(TEXT("Detached widget layout succeeds"), Result.bSuccess)) return false;
    const auto& Sizes = Result.Result->GetArrayField(TEXT("node_sizes"));
    TestEqual(TEXT("One actual widget measured"), Sizes.Num(), 1);
    if (Sizes.Num()) TestTrue(TEXT("Width measured"), Sizes[0]->AsObject()->GetNumberField(TEXT("width")) > 0);
    TestEqual(TEXT("Dry run preserves position"), Node->NodePosX, 123);
    TestNull(TEXT("No asset editor instantiated"), GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorForAsset(BP, false));
    return true;
}
#endif
