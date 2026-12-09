#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "MonolithBlueprintLayoutActions.h"
#include "Engine/Blueprint.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_Knot.h"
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
    Params->SetBoolField(TEXT("dry_run"),false);
    auto Positioned=FMonolithBlueprintLayoutActions::HandleAutoLayout(Params);
    if (!TestTrue(TEXT("State fixture positioned"),Positioned.bSuccess)) return false;
    TMap<FString,FIntPoint> Original;
    for (UEdGraphNode* Node : Graph->Nodes) Original.Add(Node->GetName(),FIntPoint(Node->NodePosX,Node->NodePosY));
    Params->SetBoolField(TEXT("dry_run"),true);Params->RemoveField(TEXT("graph_path"));
    Params->SetBoolField(TEXT("all_graphs"),true);Params->SetBoolField(TEXT("preserve_state_machines"),true);
    auto Kept=FMonolithBlueprintLayoutActions::HandleAutoLayout(Params);
    TestTrue(TEXT("Preserved state-machine batch succeeds"),Kept.bSuccess && Kept.Result->GetBoolField(TEXT("success")));
    if (Kept.bSuccess)
    {
        TestEqual(TEXT("State container included in coverage"),Kept.Result->GetIntegerField(TEXT("graph_count")),1);
        TestEqual(TEXT("State container explicitly preserved"),Kept.Result->GetIntegerField(TEXT("preserved_state_machine_count")),1);
        TestEqual(TEXT("Preserved container predicts no movement"),Kept.Result->GetIntegerField(TEXT("nodes_repositioned")),0);
    }
    for (UEdGraphNode* Node : Graph->Nodes)
        TestEqual(TEXT("Preserved state coordinates untouched"),FIntPoint(Node->NodePosX,Node->NodePosY),Original[Node->GetName()]);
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
    Node->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, TEXT("SecondMeasuredRow"));
    Graph->AddNode(Node, false, false);
    auto Params = MakeShared<FJsonObject>();
    Params->SetStringField(TEXT("asset_path"), BP->GetPathName());
    Params->SetStringField(TEXT("graph_path"), Graph->GetPathName());
    Params->SetStringField(TEXT("formatter"), TEXT("monolith"));
    Params->SetStringField(TEXT("size_source"), TEXT("widget"));
    Params->SetBoolField(TEXT("dry_run"), true);
    // Measurement excludes temporary preview controls and restores the user's
    // existing debug selection without creating a preview scene.
    BP->GeneratedClass = UEdGraphNode::StaticClass();
    UObject* DebugSelection = Node;
    BP->SetObjectBeingDebugged(DebugSelection);
    auto Result = FMonolithBlueprintLayoutActions::HandleAutoLayout(Params);
    TestEqual(TEXT("Detached measurement restores the debug selection"), BP->GetObjectBeingDebugged(), DebugSelection);
    BP->SetObjectBeingDebugged(nullptr);
    if (!TestTrue(TEXT("Detached widget layout succeeds"), Result.bSuccess)) return false;
    const auto& Sizes = Result.Result->GetArrayField(TEXT("node_sizes"));
    TestEqual(TEXT("One actual widget measured"), Sizes.Num(), 1);
    if (Sizes.Num()) TestTrue(TEXT("Width measured"), Sizes[0]->AsObject()->GetNumberField(TEXT("width")) > 0);
    if (Sizes.Num())
    {
        const auto& Pins = Sizes[0]->AsObject()->GetArrayField(TEXT("pin_offsets"));
        TestEqual(TEXT("Both pin icons measured"), Pins.Num(), 2);
        if (Pins.Num() == 2)
            TestTrue(TEXT("Input rows have distinct measured heights"),
                Pins[0]->AsObject()->GetNumberField(TEXT("y")) != Pins[1]->AsObject()->GetNumberField(TEXT("y")));
    }
    TestEqual(TEXT("The actual optimizer is reported"), Result.Result->GetStringField(TEXT("dataflow_optimizer")), FString(TEXT("global_pins_routes_v2")));
    TestEqual(TEXT("Dry run preserves position"), Node->NodePosX, 123);
    TestNull(TEXT("No asset editor instantiated"), GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorForAsset(BP, false));
    return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithParallelGraphLayoutTest,
    "Monolith.Blueprint.Layout.ParallelBatchSingleWriter",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithParallelGraphLayoutTest::RunTest(const FString&)
{
    UBlueprint* BP=NewObject<UBlueprint>(GetTransientPackage(),NAME_None,RF_Transactional);
    TArray<UEdGraphNode*> AllNodes;
    for (int32 G=0;G<8;++G)
    {
        UEdGraph* Graph=NewObject<UEdGraph>(BP,FName(*FString::Printf(TEXT("Parallel_%d"),G)),RF_Transactional);
        Graph->Schema=UEdGraphSchema_K2::StaticClass();BP->UbergraphPages.Add(Graph);
        TArray<UEdGraphNode*> Nodes;
        for (int32 I=0;I<26;++I)
        {
            UEdGraphNode* N=NewObject<UK2Node_VariableGet>(Graph,NAME_None,RF_Transactional);
            N->CreateNewGuid();N->NodePosX=123;N->NodePosY=456;
            N->CreatePin(EGPD_Input,UEdGraphSchema_K2::PC_Boolean,TEXT("In"));
            N->CreatePin(EGPD_Output,UEdGraphSchema_K2::PC_Boolean,TEXT("Out"));
            Graph->AddNode(N,false,false);Nodes.Add(N);AllNodes.Add(N);
        }
        for (int32 I=1;I<25;++I)
        {
            Nodes[0]->Pins[1]->MakeLinkTo(Nodes[I]->Pins[0]);
            Nodes[I]->Pins[1]->MakeLinkTo(Nodes[25]->Pins[0]);
        }
    }
    auto P=MakeShared<FJsonObject>();P->SetStringField(TEXT("asset_path"),BP->GetPathName());
    P->SetBoolField(TEXT("all_graphs"),true);P->SetBoolField(TEXT("dry_run"),true);
    P->SetStringField(TEXT("formatter"),TEXT("monolith"));P->SetNumberField(TEXT("jobs"),1);
    auto Serial=FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    if (!TestTrue(TEXT("Serial batch succeeds"),Serial.bSuccess)) return false;
    P->SetNumberField(TEXT("jobs"),4);
    auto Parallel=FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    if (!TestTrue(TEXT("Parallel batch succeeds"),Parallel.bSuccess)) return false;
    TestEqual(TEXT("All graphs covered"),Parallel.Result->GetIntegerField(TEXT("graph_count")),8);
    TestEqual(TEXT("Four pure compute workers used"),Parallel.Result->GetIntegerField(TEXT("workers_used")),4);
    TestTrue(TEXT("Pure computations overlap"),Parallel.Result->GetIntegerField(TEXT("peak_compute_concurrency"))>1);
    TestEqual(TEXT("Only game thread owns writes"),Parallel.Result->GetStringField(TEXT("write_owner")),FString(TEXT("game_thread")));
    const auto& A=Serial.Result->GetArrayField(TEXT("graphs"));const auto& B=Parallel.Result->GetArrayField(TEXT("graphs"));
    for (int32 G=0;G<A.Num();++G)
    {
        const auto& Left=A[G]->AsObject()->GetArrayField(TEXT("positions"));const auto& Right=B[G]->AsObject()->GetArrayField(TEXT("positions"));
        for (int32 I=0;I<Left.Num();++I)
        {
            TestEqual(TEXT("Serial/parallel X identical"),Left[I]->AsObject()->GetNumberField(TEXT("x")),Right[I]->AsObject()->GetNumberField(TEXT("x")));
            TestEqual(TEXT("Serial/parallel Y identical"),Left[I]->AsObject()->GetNumberField(TEXT("y")),Right[I]->AsObject()->GetNumberField(TEXT("y")));
        }
    }
    for (UEdGraphNode* Node : AllNodes) TestEqual(TEXT("Workers cannot modify nodes"),Node->NodePosX,123);
    P->SetBoolField(TEXT("dry_run"),false);
    auto Applied=FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestTrue(TEXT("One owner applies batch"),Applied.bSuccess && Applied.Result->GetBoolField(TEXT("write_performed")));
    P->SetBoolField(TEXT("dry_run"),true);
    auto Repeat=FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
    TestTrue(TEXT("Repeated parallel layout stable"),Repeat.bSuccess && Repeat.Result->GetIntegerField(TEXT("nodes_repositioned"))==0);
    P->SetNumberField(TEXT("jobs"),0);
    TestFalse(TEXT("Invalid worker count rejected"),FMonolithBlueprintLayoutActions::HandleAutoLayout(P).bSuccess);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithWrappedGraphLayoutTest,
    "Monolith.Blueprint.Layout.WrappedChunksAndComments",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithWrappedGraphLayoutTest::RunTest(const FString&)
{
    // 1. Long exec chain with pure feeders (no comments) -> automatic chunk wrapping.
    {
        UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
        UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("WrappedChunks"), RF_Transactional);
        Graph->Schema = UEdGraphSchema_K2::StaticClass();
        BP->UbergraphPages.Add(Graph);

        TArray<UEdGraphNode*> ExecNodes;
        for (int32 S = 0; S < 12; ++S)
        {
            UEdGraphNode* Exec = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
            Exec->CreateNewGuid();
            Exec->NodePosX = S * 40; Exec->NodePosY = 0;
            Exec->NodeWidth = 220; Exec->NodeHeight = 90;
            Exec->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, TEXT("InExec"));
            Exec->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, TEXT("OutExec"));
            Exec->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, TEXT("DataIn"));
            Graph->AddNode(Exec, false, false);

            UEdGraphNode* Feed = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
            Feed->CreateNewGuid();
            Feed->NodePosX = S * 40; Feed->NodePosY = 100;
            Feed->NodeWidth = 180; Feed->NodeHeight = 60;
            Feed->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Boolean, TEXT("Val"));
            Graph->AddNode(Feed, false, false);

            Feed->Pins[0]->MakeLinkTo(Exec->Pins[2]);
            if (S > 0) ExecNodes[S - 1]->Pins[1]->MakeLinkTo(Exec->Pins[0]);
            ExecNodes.Add(Exec);
        }

        auto P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("asset_path"), BP->GetPathName());
        P->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        P->SetStringField(TEXT("formatter"), TEXT("monolith"));
        P->SetNumberField(TEXT("horizontal_spacing"), 96);
        P->SetNumberField(TEXT("vertical_spacing"), 32);
        P->SetNumberField(TEXT("max_width"), 1400);
        P->SetStringField(TEXT("wrap_mode"), TEXT("chunks"));
        P->SetBoolField(TEXT("dry_run"), false);

        auto R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        if (!TestTrue(TEXT("Wrapped chunks layout succeeds"), R.bSuccess)) return false;
        TestTrue(TEXT("Wrapped flag set"), R.Result->GetBoolField(TEXT("wrapped")));
        TestTrue(TEXT("Wrapped into multiple rows"), R.Result->GetIntegerField(TEXT("wrapped_rows")) >= 2);
        TestEqual(TEXT("Zero overlaps"), R.Result->GetIntegerField(TEXT("overlap_count")), 0);

        int32 MaxRight = 0;
        for (UEdGraphNode* N : Graph->Nodes) MaxRight = FMath::Max(MaxRight, N->NodePosX + N->NodeWidth);
        TestTrue(TEXT("Width bounded near max_width"), MaxRight <= 1700);

        // Second application must be idempotent.
        auto Repeat = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        TestTrue(TEXT("Repeated chunk wrap succeeds"), Repeat.bSuccess);
        if (Repeat.bSuccess)
            TestEqual(TEXT("Repeated chunk wrap is stable"), Repeat.Result->GetIntegerField(TEXT("nodes_repositioned")), 0);

        // Parameter validation checks.
        P->SetNumberField(TEXT("max_width"), 100);
        TestFalse(TEXT("Too-small max_width rejected"), FMonolithBlueprintLayoutActions::HandleAutoLayout(P).bSuccess);
        P->SetNumberField(TEXT("max_width"), 1400);
        P->SetStringField(TEXT("wrap_mode"), TEXT("invalid_mode"));
        TestFalse(TEXT("Invalid wrap_mode rejected"), FMonolithBlueprintLayoutActions::HandleAutoLayout(P).bSuccess);
    }

    // 2. Semantic comment regions + top overview banner -> wrap_mode='auto' preserves regions and wraps rows.
    {
        UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
        UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("WrappedComments"), RF_Transactional);
        Graph->Schema = UEdGraphSchema_K2::StaticClass();
        BP->UbergraphPages.Add(Graph);

        UEdGraphNode_Comment* Banner = NewObject<UEdGraphNode_Comment>(Graph, TEXT("OverviewBanner"), RF_Transactional);
        Banner->CreateNewGuid();
        Banner->NodeComment = TEXT("Overview Banner");
        Banner->NodePosX = 0; Banner->NodePosY = -200; Banner->NodeWidth = 900; Banner->NodeHeight = 120;
        Graph->AddNode(Banner, false, false);

        TArray<UEdGraphNode_Comment*> RegionComments;
        UEdGraphNode* PrevExec = nullptr;
        for (int32 Reg = 0; Reg < 3; ++Reg)
        {
            const int32 BaseX = Reg * 900;
            UEdGraphNode_Comment* Box = NewObject<UEdGraphNode_Comment>(Graph, FName(*FString::Printf(TEXT("Region_%d"), Reg)), RF_Transactional);
            Box->CreateNewGuid();
            Box->NodeComment = FString::Printf(TEXT("Section %d"), Reg + 1);
            Box->NodePosX = BaseX - 20; Box->NodePosY = 0; Box->NodeWidth = 700; Box->NodeHeight = 300;
            Graph->AddNode(Box, false, false);
            RegionComments.Add(Box);

            for (int32 I = 0; I < 3; ++I)
            {
                UEdGraphNode* N = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
                N->CreateNewGuid();
                N->NodePosX = BaseX + I * 200; N->NodePosY = 80;
                N->NodeWidth = 180; N->NodeHeight = 80;
                N->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, TEXT("In"));
                N->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, TEXT("Out"));
                Graph->AddNode(N, false, false);
                if (PrevExec) PrevExec->Pins[1]->MakeLinkTo(N->Pins[0]);
                PrevExec = N;
            }
        }

        auto P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("asset_path"), BP->GetPathName());
        P->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        P->SetStringField(TEXT("formatter"), TEXT("monolith"));
        P->SetNumberField(TEXT("horizontal_spacing"), 80);
        P->SetNumberField(TEXT("vertical_spacing"), 32);
        P->SetNumberField(TEXT("max_width"), 1500);
        P->SetStringField(TEXT("wrap_mode"), TEXT("auto"));
        P->SetBoolField(TEXT("dry_run"), false);

        auto R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        if (!TestTrue(TEXT("Wrapped comment regions layout succeeds"), R.bSuccess)) return false;
        TestEqual(TEXT("Three semantic regions preserved"), R.Result->GetIntegerField(TEXT("wrapped_regions")), 3);
        TestTrue(TEXT("Comment regions wrapped into >= 2 rows"), R.Result->GetIntegerField(TEXT("wrapped_rows")) >= 2);
        TestEqual(TEXT("Zero overlaps"), R.Result->GetIntegerField(TEXT("overlap_count")), 0);
        TestTrue(TEXT("Banner stays above first region"), Banner->NodePosY + Banner->NodeHeight <= RegionComments[0]->NodePosY);

        auto Repeat = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        TestTrue(TEXT("Repeated comment wrap succeeds"), Repeat.bSuccess);
        if (Repeat.bSuccess)
            TestEqual(TEXT("Repeated comment wrap is stable"), Repeat.Result->GetIntegerField(TEXT("nodes_repositioned")), 0);
    }

    // 3. Regression: unassigned neighbor node attached to a comment region must be enclosed inside its resized box.
    {
        UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
        UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("UnassignedEnclosure"), RF_Transactional);
        Graph->Schema = UEdGraphSchema_K2::StaticClass();
        BP->UbergraphPages.Add(Graph);

        UEdGraphNode_Comment* BoxA = NewObject<UEdGraphNode_Comment>(Graph, TEXT("BoxA"), RF_Transactional);
        BoxA->CreateNewGuid(); BoxA->NodeComment = TEXT("Block A");
        BoxA->NodePosX = 0; BoxA->NodePosY = 0; BoxA->NodeWidth = 300; BoxA->NodeHeight = 200;
        Graph->AddNode(BoxA, false, false);

        UEdGraphNode_Comment* BoxB = NewObject<UEdGraphNode_Comment>(Graph, TEXT("BoxB"), RF_Transactional);
        BoxB->CreateNewGuid(); BoxB->NodeComment = TEXT("Block B");
        BoxB->NodePosX = 900; BoxB->NodePosY = 0; BoxB->NodeWidth = 300; BoxB->NodeHeight = 200;
        Graph->AddNode(BoxB, false, false);

        auto MakeExecNode = [&](int32 X, int32 Y)
        {
            UEdGraphNode* N = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
            N->CreateNewGuid(); N->NodePosX = X; N->NodePosY = Y; N->NodeWidth = 200; N->NodeHeight = 80;
            N->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, TEXT("In"));
            N->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, TEXT("Out"));
            Graph->AddNode(N, false, false);
            return N;
        };
        UEdGraphNode* A1 = MakeExecNode(40, 60);
        UEdGraphNode* A2Outside = MakeExecNode(420, 60); // intentionally outside BoxA, linked from A1
        UEdGraphNode* B1 = MakeExecNode(940, 60);
        A1->Pins[1]->MakeLinkTo(A2Outside->Pins[0]);
        A2Outside->Pins[1]->MakeLinkTo(B1->Pins[0]);

        auto P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("asset_path"), BP->GetPathName());
        P->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        P->SetStringField(TEXT("formatter"), TEXT("monolith"));
        P->SetNumberField(TEXT("horizontal_spacing"), 80);
        P->SetNumberField(TEXT("vertical_spacing"), 32);
        P->SetNumberField(TEXT("max_width"), 2000);
        P->SetStringField(TEXT("wrap_mode"), TEXT("comments"));
        P->SetBoolField(TEXT("dry_run"), false);

        auto R = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        if (!TestTrue(TEXT("Unassigned enclosure layout succeeds"), R.bSuccess)) return false;
        const bool bInsideA = A2Outside->NodePosX >= BoxA->NodePosX && (A2Outside->NodePosX + A2Outside->NodeWidth) <= (BoxA->NodePosX + BoxA->NodeWidth);
        const bool bInsideB = A2Outside->NodePosX >= BoxB->NodePosX && (A2Outside->NodePosX + A2Outside->NodeWidth) <= (BoxB->NodePosX + BoxB->NodeWidth);
        TestTrue(TEXT("Attached unassigned node is strictly inside its assigned comment box"), bInsideA || bInsideB);
    }

    // 4. Explicit regions + banner + replace_existing_comments (dry_run, apply, idempotency, validation).
    {
        UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
        UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("ExplicitSemanticRegions"), RF_Transactional);
        Graph->Schema = UEdGraphSchema_K2::StaticClass();
        BP->UbergraphPages.Add(Graph);

        UEdGraphNode_Comment* Stale = NewObject<UEdGraphNode_Comment>(Graph, TEXT("StaleComment"), RF_Transactional);
        Stale->CreateNewGuid(); Stale->NodeComment = TEXT("Old Box");
        Stale->NodePosX = 0; Stale->NodePosY = 0; Stale->NodeWidth = 5000; Stale->NodeHeight = 5000;
        Graph->AddNode(Stale, false, false);

        TArray<UEdGraphNode*> Nodes;
        for (int32 I = 0; I < 9; ++I)
        {
            UEdGraphNode* N = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
            N->CreateNewGuid();
            N->NodePosX = I * 60; N->NodePosY = 0; N->NodeWidth = 180; N->NodeHeight = 80;
            N->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, TEXT("In"));
            N->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, TEXT("Out"));
            Graph->AddNode(N, false, false);
            if (I > 0) Nodes[I - 1]->Pins[1]->MakeLinkTo(N->Pins[0]);
            Nodes.Add(N);
        }

        auto BuildRegionsParam = [&]()
        {
            TArray<TSharedPtr<FJsonValue>> Arr;
            for (int32 R = 0; R < 3; ++R)
            {
                auto Obj = MakeShared<FJsonObject>();
                Obj->SetStringField(TEXT("title"), FString::Printf(TEXT("%d. Semantic Block %d\nDetail line"), R + 1, R + 1));
                TArray<TSharedPtr<FJsonValue>> NIds;
                for (int32 K = 0; K < 3; ++K) NIds.Add(MakeShared<FJsonValueString>(Nodes[R * 3 + K]->GetName()));
                Obj->SetArrayField(TEXT("nodes"), NIds);
                TArray<TSharedPtr<FJsonValue>> Col = {
                    MakeShared<FJsonValueNumber>(0.2 + 0.1 * R),
                    MakeShared<FJsonValueNumber>(0.4),
                    MakeShared<FJsonValueNumber>(0.6)
                };
                Obj->SetArrayField(TEXT("color"), Col);
                Arr.Add(MakeShared<FJsonValueObject>(Obj));
            }
            return Arr;
        };

        auto P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("asset_path"), BP->GetPathName());
        P->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        P->SetNumberField(TEXT("horizontal_spacing"), 80);
        P->SetNumberField(TEXT("vertical_spacing"), 32);
        P->SetNumberField(TEXT("max_width"), 1600);
        P->SetStringField(TEXT("wrap_mode"), TEXT("comments"));
        P->SetArrayField(TEXT("regions"), BuildRegionsParam());
        P->SetStringField(TEXT("banner"), TEXT("ExplicitRegions | Overview Banner"));
        P->SetBoolField(TEXT("replace_existing_comments"), true);
        P->SetBoolField(TEXT("dry_run"), true);

        auto Dry = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        if (!TestTrue(TEXT("Explicit regions dry_run succeeds"), Dry.bSuccess)) return false;
        TestTrue(TEXT("dry_run reports regions_layout"), Dry.Result->HasField(TEXT("regions_layout")));
        TestTrue(TEXT("dry_run reports banner_layout"), Dry.Result->HasField(TEXT("banner_layout")));
        TestTrue(TEXT("dry_run does not remove stale comment"), Graph->Nodes.Contains(Stale));

        P->SetBoolField(TEXT("dry_run"), false);
        auto Applied = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        if (!TestTrue(TEXT("Explicit regions apply succeeds"), Applied.bSuccess)) return false;
        TestEqual(TEXT("Stale comment removed"), Applied.Result->GetIntegerField(TEXT("comments_removed")), 1);
        TestEqual(TEXT("3 region + 1 banner comments created"), Applied.Result->GetIntegerField(TEXT("comments_created")), 4);
        TestFalse(TEXT("Stale comment no longer in graph"), Graph->Nodes.Contains(Stale));
        TestEqual(TEXT("3 wrapped regions"), Applied.Result->GetIntegerField(TEXT("wrapped_regions")), 3);
        TestTrue(TEXT("Wrapped into >= 2 rows"), Applied.Result->GetIntegerField(TEXT("wrapped_rows")) >= 2);
        TestEqual(TEXT("Zero overlaps"), Applied.Result->GetIntegerField(TEXT("overlap_count")), 0);

        // Subsequent geometric comment layout (without regions param) must be 100% stable!
        auto P2 = MakeShared<FJsonObject>();
        P2->SetStringField(TEXT("asset_path"), BP->GetPathName());
        P2->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        P2->SetNumberField(TEXT("horizontal_spacing"), 80);
        P2->SetNumberField(TEXT("vertical_spacing"), 32);
        P2->SetNumberField(TEXT("max_width"), 1600);
        P2->SetStringField(TEXT("wrap_mode"), TEXT("comments"));
        P2->SetBoolField(TEXT("dry_run"), false);
        auto Stable = FMonolithBlueprintLayoutActions::HandleAutoLayout(P2);
        if (!TestTrue(TEXT("Follow-up wrap_mode=comments succeeds"), Stable.bSuccess)) return false;
        TestEqual(TEXT("Follow-up wrap_mode=comments is idempotent"), Stable.Result->GetIntegerField(TEXT("nodes_repositioned")), 0);

        // Validation failure cases.
        auto BadUnknown = MakeShared<FJsonObject>();
        BadUnknown->Values = P->Values;
        auto BadReg = MakeShared<FJsonObject>();
        BadReg->SetStringField(TEXT("title"), TEXT("Bad"));
        BadReg->SetArrayField(TEXT("nodes"), {MakeShared<FJsonValueString>(TEXT("NoSuchNode_XYZ"))});
        BadUnknown->SetArrayField(TEXT("regions"), {MakeShared<FJsonValueObject>(BadReg)});
        TestFalse(TEXT("Unknown node in regions rejected"), FMonolithBlueprintLayoutActions::HandleAutoLayout(BadUnknown).bSuccess);

        auto BadReplace = MakeShared<FJsonObject>();
        BadReplace->SetStringField(TEXT("asset_path"), BP->GetPathName());
        BadReplace->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        BadReplace->SetBoolField(TEXT("replace_existing_comments"), true);
        TestFalse(TEXT("replace_existing_comments without regions/banner rejected"), FMonolithBlueprintLayoutActions::HandleAutoLayout(BadReplace).bSuccess);
    }

    // 5. Cross-row corridor rerouting (route_cross_row_wires): dry_run, 4-dot apply, multi-wire lane separation, idempotency, and collapse.
    {
        UBlueprint* BP = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transactional);
        UEdGraph* Graph = NewObject<UEdGraph>(BP, TEXT("CorridorRerouteTest"), RF_Transactional);
        Graph->Schema = UEdGraphSchema_K2::StaticClass();
        BP->UbergraphPages.Add(Graph);

        TArray<UEdGraphNode*> Nodes;
        for (int32 I = 0; I < 6; ++I)
        {
            UEdGraphNode* N = NewObject<UK2Node_VariableGet>(Graph, NAME_None, RF_Transactional);
            N->CreateNewGuid();
            N->NodePosX = I * 80; N->NodePosY = 0; N->NodeWidth = 200; N->NodeHeight = 90;
            N->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, TEXT("InExec"));
            N->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, TEXT("OutExec"));
            N->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Real, TEXT("InVal"));
            N->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Real, TEXT("OutVal"));
            Graph->AddNode(N, false, false);
            if (I > 0) Nodes[I - 1]->Pins[1]->MakeLinkTo(N->Pins[0]);
            Nodes.Add(N);
        }
        // Add a second cross-row data wire from Node 2 -> Node 3 alongside the exec wire.
        Nodes[2]->Pins[3]->MakeLinkTo(Nodes[3]->Pins[2]);

        TArray<TSharedPtr<FJsonValue>> Regs;
        for (int32 R = 0; R < 2; ++R)
        {
            auto Obj = MakeShared<FJsonObject>();
            Obj->SetStringField(TEXT("title"), FString::Printf(TEXT("Row %d Block"), R + 1));
            TArray<TSharedPtr<FJsonValue>> Ids;
            for (int32 K = 0; K < 3; ++K) Ids.Add(MakeShared<FJsonValueString>(Nodes[R * 3 + K]->GetName()));
            Obj->SetArrayField(TEXT("nodes"), Ids);
            Regs.Add(MakeShared<FJsonValueObject>(Obj));
        }

        auto P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("asset_path"), BP->GetPathName());
        P->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        P->SetNumberField(TEXT("horizontal_spacing"), 80);
        P->SetNumberField(TEXT("vertical_spacing"), 32);
        P->SetNumberField(TEXT("max_width"), 1000);
        P->SetStringField(TEXT("wrap_mode"), TEXT("comments"));
        P->SetArrayField(TEXT("regions"), Regs);
        P->SetBoolField(TEXT("replace_existing_comments"), true);
        P->SetBoolField(TEXT("route_cross_row_wires"), true);
        P->SetBoolField(TEXT("dry_run"), true);

        auto Dry = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        if (!TestTrue(TEXT("Corridor reroute dry_run succeeds"), Dry.bSuccess)) return false;
        TestEqual(TEXT("Wrapped into 2 rows"), Dry.Result->GetIntegerField(TEXT("wrapped_rows")), 2);
        TestTrue(TEXT("dry_run reports cross_row_routes"), Dry.Result->HasField(TEXT("cross_row_routes")));
        if (Dry.Result->HasField(TEXT("cross_row_routes")))
        {
            const auto& Routes = Dry.Result->GetArrayField(TEXT("cross_row_routes"));
            TestEqual(TEXT("2 cross-row routes planned (exec + data)"), Routes.Num(), 2);
            if (Routes.Num() == 2)
            {
                const auto& WP0 = Routes[0]->AsObject()->GetArrayField(TEXT("waypoints"));
                const auto& WP1 = Routes[1]->AsObject()->GetArrayField(TEXT("waypoints"));
                TestTrue(TEXT("Each route has 4 pin-aligned waypoints"), WP0.Num() == 4 && WP1.Num() == 4);
                // Corridor Y lanes (waypoint index 1) must be distinct so parallel wires do not overlap.
                const double Y0 = WP0[1]->AsArray()[1]->AsNumber();
                const double Y1 = WP1[1]->AsArray()[1]->AsNumber();
                TestTrue(TEXT("Parallel cross-row wires occupy distinct gutter Y lanes"), FMath::Abs(Y0 - Y1) >= 10.0);
            }
        }
        int32 KnotsAfterDry = 0;
        for (UEdGraphNode* N : Graph->Nodes) if (Cast<UK2Node_Knot>(N)) ++KnotsAfterDry;
        TestEqual(TEXT("dry_run creates 0 knots"), KnotsAfterDry, 0);

        // Apply
        P->SetBoolField(TEXT("dry_run"), false);
        auto Applied = FMonolithBlueprintLayoutActions::HandleAutoLayout(P);
        if (!TestTrue(TEXT("Corridor reroute apply succeeds"), Applied.bSuccess)) return false;
        TestEqual(TEXT("8 knots created for 2 x 4-dot routes"), Applied.Result->GetIntegerField(TEXT("reroutes_created")), 8);
        TestEqual(TEXT("Zero overlaps"), Applied.Result->GetIntegerField(TEXT("overlap_count")), 0);

        // Repeat call (without regions, pure geometric wrap_mode=comments + route_cross_row_wires) must be 100% idempotent!
        auto PRepeat = MakeShared<FJsonObject>();
        PRepeat->SetStringField(TEXT("asset_path"), BP->GetPathName());
        PRepeat->SetStringField(TEXT("graph_path"), Graph->GetPathName());
        PRepeat->SetNumberField(TEXT("horizontal_spacing"), 80);
        PRepeat->SetNumberField(TEXT("vertical_spacing"), 32);
        PRepeat->SetNumberField(TEXT("max_width"), 1000);
        PRepeat->SetStringField(TEXT("wrap_mode"), TEXT("comments"));
        PRepeat->SetBoolField(TEXT("route_cross_row_wires"), true);
        PRepeat->SetBoolField(TEXT("dry_run"), false);
        auto Repeat = FMonolithBlueprintLayoutActions::HandleAutoLayout(PRepeat);
        if (!TestTrue(TEXT("Repeat corridor reroute succeeds"), Repeat.bSuccess)) return false;
        TestEqual(TEXT("Repeat moves 0 nodes"), Repeat.Result->GetIntegerField(TEXT("nodes_repositioned")), 0);
        TestEqual(TEXT("Repeat creates 0 reroutes"), Repeat.Result->GetIntegerField(TEXT("reroutes_created")), 0);
        TestEqual(TEXT("Repeat removes 0 reroutes"), Repeat.Result->GetIntegerField(TEXT("reroutes_removed")), 0);

        // Unwrap back to single row (max_width=5000) -> stale corridor knots cleanly removed & direct links restored!
        PRepeat->SetNumberField(TEXT("max_width"), 5000);
        auto Unwrapped = FMonolithBlueprintLayoutActions::HandleAutoLayout(PRepeat);
        if (!TestTrue(TEXT("Unwrap collapse succeeds"), Unwrapped.bSuccess)) return false;
        TestEqual(TEXT("All 8 corridor knots removed on 1-row unwrap"), Unwrapped.Result->GetIntegerField(TEXT("reroutes_removed")), 8);
        TestTrue(TEXT("Direct exec link restored"), Nodes[2]->Pins[1]->LinkedTo.Contains(Nodes[3]->Pins[0]));
        TestTrue(TEXT("Direct data link restored"), Nodes[2]->Pins[3]->LinkedTo.Contains(Nodes[3]->Pins[2]));
    }
    return true;
}

#endif
