#include "MonolithNativeStateMachineLayout.h"
#include "MonolithStateMachineLayout.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "Engine/Blueprint.h"
#include "Framework/Application/SlateApplication.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Modules/ModuleManager.h"
#include "NodeFactory.h"
#include "SGraphNode.h"
#include "SGraphPanel.h"
#include "Misc/ScopeExit.h"
#include "Layout/Children.h"
#include "Widgets/SWindow.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"

namespace MonolithNativeStateMachineLayout
{
namespace Numeric=MonolithStateMachineLayout;

static bool IsClass(const UObject* Object,const TCHAR* Name)
{
    for (const UClass* C=Object->GetClass();C;C=C->GetSuperClass()) if (C->GetFName()==FName(Name)) return true;
    return false;
}
static TSharedPtr<FJsonObject> QualityJson(const Numeric::Quality& Q)
{
    auto J=MakeShared<FJsonObject>();
    J->SetNumberField(TEXT("state_overlaps"),Q.StateOverlaps);
    J->SetNumberField(TEXT("badge_state_overlaps"),Q.BadgeStateOverlaps);
    J->SetNumberField(TEXT("badge_clearance_violations"),Q.BadgeClearanceViolations);
    J->SetNumberField(TEXT("wire_state_overlaps"),Q.WireStateOverlaps);
    J->SetNumberField(TEXT("edge_crossings_estimate"),Q.Crossings);
    J->SetBoolField(TEXT("clear"),Q.Clear());return J;
}
static TSharedPtr<SGraphPanel> FindOpenPanel(UEdGraph* Graph)
{
    TArray<TSharedRef<SWidget>> Pending;
    for (const auto& Window : FSlateApplication::Get().GetTopLevelWindows()) Pending.Add(Window);
    TSet<const SWidget*> Seen;
    while (!Pending.IsEmpty())
    {
        const auto Widget=Pending.Pop(EAllowShrinking::No);
        if (Seen.Contains(&Widget.Get())) continue;Seen.Add(&Widget.Get());
        if (!Widget->GetVisibility().IsVisible()) continue;
        if (Widget->GetType()==FName(TEXT("SGraphPanel")))
        {
            const auto Panel=StaticCastSharedRef<SGraphPanel>(Widget);
            if (Panel->GetGraphObj()==Graph) return Panel;
            continue;
        }
        if (Widget->GetType()==FName(TEXT("SWindow")))
            for (const auto& Child : StaticCastSharedRef<SWindow>(Widget)->GetChildWindows()) Pending.Add(Child);
        if (FChildren* Children=Widget->GetChildren())
            for (int I=0;I<Children->Num();++I) Pending.Add(Children->GetChildAt(I));
    }
    return nullptr;
}

FMonolithActionResult Handle(UBlueprint* BP,UEdGraph* Graph,const TSharedPtr<FJsonObject>& Params,bool DryRun)
{
    if (!IsInGameThread() || !IsClass(Graph,TEXT("AnimationStateMachineGraph")))
        return FMonolithActionResult::Error(TEXT("native_avoidance requires an animation state-machine graph on the game thread."));
    if (!FSlateApplication::IsInitialized() || IsRunningCommandlet())
        return FMonolithActionResult::Error(TEXT("native_avoidance requires native widget sizes in an interactive Slate editor."));
    if (!FModuleManager::Get().LoadModulePtr<IModuleInterface>(TEXT("AnimationBlueprintEditor")))
        return FMonolithActionResult::Error(TEXT("AnimationBlueprintEditor is unavailable; no coordinates changed."));

    TArray<UEdGraphNode*> StateNodes,TransitionNodes;TSet<FGuid> StateGuids;
    TMap<UEdGraphNode*,int32> Index;
    for (UEdGraphNode* N : Graph->Nodes)
    {
        if (!N) continue;
        if (IsClass(N,TEXT("AnimStateTransitionNode"))) TransitionNodes.Add(N);
        else if (IsClass(N,TEXT("AnimStateNodeBase")) || IsClass(N,TEXT("AnimStateEntryNode")))
        {
            if (!N->NodeGuid.IsValid() || StateGuids.Contains(N->NodeGuid))
                return FMonolithActionResult::Error(TEXT("Every state/entry requires a unique valid GUID; no coordinates changed."));
            StateGuids.Add(N->NodeGuid);Index.Add(N,StateNodes.Num());StateNodes.Add(N);
        }
        else if (!N->IsA<UEdGraphNode_Comment>())
            return FMonolithActionResult::Error(TEXT("Unsupported state-machine node type; no coordinates changed."));
    }
    if (StateNodes.IsEmpty() || StateNodes.Num()>64 || TransitionNodes.Num()>512)
        return FMonolithActionResult::Error(TEXT("native_avoidance supports 1-64 state/entry nodes and up to 512 transitions."));
    std::vector<Numeric::Node> Nodes;
    TMap<UEdGraphNode*,FVector2D> Sizes;
    const auto LivePanel=FindOpenPanel(Graph);
    bool UseLive=LivePanel.IsValid();
    if (UseLive) for (UEdGraphNode* N : Graph->Nodes)
    {
        if (!N || N->IsA<UEdGraphNode_Comment>()) continue;
        const auto Widget=LivePanel->GetNodeWidgetFromGuid(N->NodeGuid);
        if (!Widget || Widget->GetDesiredSize().X<=0 || Widget->GetDesiredSize().Y<=0) {UseLive=false;break;}
    }
    if (UseLive)
    {
        for (UEdGraphNode* N : Graph->Nodes)
            if (N && !N->IsA<UEdGraphNode_Comment>()) Sizes.Add(N,FVector2D(LivePanel->GetNodeWidgetFromGuid(N->NodeGuid)->GetDesiredSize()));
    }
    // Native state pins require a valid owner panel even during prepass. Keep
    // it empty and detached: never Update/Tick/Paint it or run second-pass
    // layout (which writes transition NodePos/CachedRotation). Destroy it
    // before any graph notification and preserve the editor's widget cache.
    else
    {
        const auto Owner=SNew(SGraphPanel).GraphObj(Graph).IsEditable(false);
        Owner->RestoreViewSettings(FVector2f::ZeroVector,1.f);
        for (UEdGraphNode* N : Graph->Nodes)
        {
            if (!N || N->IsA<UEdGraphNode_Comment>()) continue;
            const auto PreviousWidget=N->DEPRECATED_NodeWidget;
            ON_SCOPE_EXIT {N->DEPRECATED_NodeWidget=PreviousWidget;};
            const auto Widget=FNodeFactory::CreateNodeWidget(N);
            if (!Widget || !Widget->GetType().ToString().StartsWith(TEXT("SGraphNodeAnim")))
                return FMonolithActionResult::Error(TEXT("A native animation node widget is unavailable; no coordinates changed."));
            Widget->SetOwner(Owner);
            Widget->SlatePrepass(1.f);
            const FVector2D S=Widget->GetDesiredSize();
            if (!FMath::IsFinite(S.X) || !FMath::IsFinite(S.Y) || S.X<=0 || S.Y<=0)
                return FMonolithActionResult::Error(TEXT("Native node widget size is invalid; no coordinates changed."));
            // Native second-pass layout uses fractional desired sizes. Rounding
            // these before computing a midpoint accumulates visible error.
            Sizes.Add(N,S);
        }
    }
    for (UEdGraphNode* N : StateNodes)
    {
        const auto S=Sizes[N];Nodes.push_back({static_cast<double>(N->NodePosX),static_cast<double>(N->NodePosY),S.X,S.Y,IsClass(N,TEXT("AnimStateEntryNode"))});
    }
    std::vector<Numeric::Transition> Transitions;
    for (UEdGraphNode* N : TransitionNodes)
    {
        if (N->Pins.Num()!=2 || !N->Pins[0] || !N->Pins[1] || N->Pins[0]->LinkedTo.Num()!=1 || N->Pins[1]->LinkedTo.Num()!=1)
            return FMonolithActionResult::Error(TEXT("Every transition must have exactly one source and destination state."));
        UEdGraphNode* From=N->Pins[0]->LinkedTo[0]->GetOwningNode();UEdGraphNode* To=N->Pins[1]->LinkedTo[0]->GetOwningNode();
        if (!Index.Contains(From) || !Index.Contains(To) || From==To || From->Pins.Num()<2 || Nodes[Index[From]].Entry || Nodes[Index[To]].Entry)
            return FMonolithActionResult::Error(TEXT("Unsupported native transition endpoints or self-transition; no coordinates changed."));
        const FBoolProperty* Bidirectional=FindFProperty<FBoolProperty>(N->GetClass(),TEXT("Bidirectional"));
        if (!Bidirectional) return FMonolithActionResult::Error(TEXT("Native Bidirectional field is missing; no coordinates changed."));
        int Ordinal=-1,Count=0;
        for (const UEdGraphPin* Link : From->Pins[1]->LinkedTo)
        {
            const UEdGraphNode* Other=Link ? Link->GetOwningNode():nullptr;
            if (!Other || !IsClass(Other,TEXT("AnimStateTransitionNode")) || Other->Pins.Num()<2 || Other->Pins[1]->LinkedTo.Num()!=1) continue;
            if (Other->Pins[1]->LinkedTo[0]->GetOwningNode()!=To) continue;
            if (Other==N) Ordinal=Count;++Count;
        }
        if (Ordinal<0) return FMonolithActionResult::Error(TEXT("Transition output-pin order is inconsistent; no coordinates changed."));
        const auto S=Sizes[N];Transitions.push_back({Index[From],Index[To],Ordinal,Count,S.X,S.Y,Bidirectional->GetPropertyValue_InContainer(N)});
    }
    std::vector<Numeric::EntryLink> Entries;
    for (int I=0;I<StateNodes.Num();++I) if (Nodes[I].Entry)
    {
        const UEdGraphNode* N=StateNodes[I];
        if (N->Pins.Num()!=1 || !N->Pins[0] || N->Pins[0]->LinkedTo.Num()>1)
            return FMonolithActionResult::Error(TEXT("Unsupported entry pin configuration; no coordinates changed."));
        if (!N->Pins[0]->LinkedTo.IsEmpty())
        {
            UEdGraphNode* To=N->Pins[0]->LinkedTo[0]->GetOwningNode();
            if (!Index.Contains(To) || Nodes[Index[To]].Entry) return FMonolithActionResult::Error(TEXT("Entry destination is invalid."));
            Entries.push_back({I,Index[To]});
        }
    }
    std::vector<Numeric::Point> Original,Proposed;
    for (const auto& N : Nodes) Original.push_back({N.X,N.Y});
    const TArray<TSharedPtr<FJsonValue>>* Supplied=nullptr;
    const bool HasSupplied=Params->HasField(TEXT("state_positions"));
    if (HasSupplied)
    {
        if (!Params->TryGetArrayField(TEXT("state_positions"),Supplied) || !Supplied || Supplied->Num()!=StateNodes.Num())
            return FMonolithActionResult::Error(TEXT("state_positions must supply every state/conduit/entry GUID exactly once; transitions are automatic."));
        Proposed=Original;TSet<int32> Seen;
        for (const auto& Value : *Supplied)
        {
            if (!Value || Value->Type!=EJson::Object) return FMonolithActionResult::Error(TEXT("Each state position must be an object."));
            const auto P=Value->AsObject();FString Text;double X,Y;FGuid Guid;
            if (!P->TryGetStringField(TEXT("node_guid"),Text) || !FGuid::Parse(Text,Guid) || !P->TryGetNumberField(TEXT("x"),X) || !P->TryGetNumberField(TEXT("y"),Y)
                || !FMath::IsFinite(X) || !FMath::IsFinite(Y) || X!=FMath::TruncToDouble(X) || Y!=FMath::TruncToDouble(Y) || FMath::Abs(X)>10000000 || FMath::Abs(Y)>10000000)
                return FMonolithActionResult::Error(TEXT("Each supplied GUID requires finite integer x/y coordinates."));
            const int I=StateNodes.IndexOfByPredicate([&](const UEdGraphNode* N){return N->NodeGuid==Guid;});
            if (I==INDEX_NONE || Seen.Contains(I)) return FMonolithActionResult::Error(TEXT("Unknown or duplicate state GUID; no coordinates changed."));
            Seen.Add(I);Proposed[I]={X,Y};
        }
    }
    else Proposed=Numeric::Arrange(Nodes,Transitions,Entries);
    const auto Before=Numeric::Evaluate(Nodes,Transitions,Entries,Original,true);
    const auto After=Numeric::Evaluate(Nodes,Transitions,Entries,Proposed,true);
    if (!After.Clear()) return FMonolithActionResult::Error(FString::Printf(
        TEXT("Native candidate still has %d state overlaps, %d badge/state overlaps, %d badge clearance conflicts and %d wire/state overlaps; no coordinates changed."),
        After.StateOverlaps,After.BadgeStateOverlaps,After.BadgeClearanceViolations,After.WireStateOverlaps));
    const auto Geometry=Numeric::Predict(Nodes,Transitions,Entries,Proposed);
    int Moves=0;for (size_t I=0;I<Nodes.size();++I) if (Proposed[I].X!=Original[I].X || Proposed[I].Y!=Original[I].Y) ++Moves;
    if (!DryRun && Moves)
    {
        FScopedTransaction Transaction(NSLOCTEXT("Monolith","NativeStateMachineLayout","Monolith: arrange native state machine"));
        BP->Modify();Graph->Modify();
        for (int I=0;I<StateNodes.Num();++I)
            if (Proposed[I].X!=Original[I].X || Proposed[I].Y!=Original[I].Y)
            {StateNodes[I]->Modify();StateNodes[I]->NodePosX=static_cast<int32>(Proposed[I].X);StateNodes[I]->NodePosY=static_cast<int32>(Proposed[I].Y);}
        Graph->NotifyGraphChanged();FBlueprintEditorUtils::MarkBlueprintAsModified(BP);
    }
    auto Result=MakeShared<FJsonObject>();TArray<TSharedPtr<FJsonValue>> Positions,NodeSizes;
    for (UEdGraphNode* N : Graph->Nodes)
    {
        if (!N) continue;
        const bool State=Index.Contains(N);const int TI=TransitionNodes.IndexOfByKey(N);
        auto P=MakeShared<FJsonObject>();P->SetStringField(TEXT("node_name"),N->GetName());P->SetStringField(TEXT("node_id"),N->NodeGuid.ToString());
        const Numeric::Point Pos=State ? Proposed[Index[N]] : TI!=INDEX_NONE ? Numeric::Point{Geometry.Badges[TI].Bounds.X,Geometry.Badges[TI].Bounds.Y}:Numeric::Point{static_cast<double>(N->NodePosX),static_cast<double>(N->NodePosY)};
        P->SetNumberField(TEXT("x"),Pos.X);P->SetNumberField(TEXT("y"),Pos.Y);P->SetBoolField(TEXT("automatic_transition"),TI!=INDEX_NONE);Positions.Add(MakeShared<FJsonValueObject>(P));
        auto S=MakeShared<FJsonObject>();S->SetStringField(TEXT("node_id"),N->GetName());S->SetStringField(TEXT("node_guid"),N->NodeGuid.ToString());
        const FVector2D Size=Sizes.Contains(N) ? Sizes[N]:FVector2D(N->NodeWidth,N->NodeHeight);
        S->SetNumberField(TEXT("width"),Size.X);S->SetNumberField(TEXT("height"),Size.Y);
        const auto O=State ? Original[Index[N]]:Numeric::Point{static_cast<double>(N->NodePosX),static_cast<double>(N->NodePosY)};
        S->SetNumberField(TEXT("original_x"),O.X);S->SetNumberField(TEXT("original_y"),O.Y);NodeSizes.Add(MakeShared<FJsonValueObject>(S));
    }
    Result->SetStringField(TEXT("asset_path"),BP->GetPathName());Result->SetStringField(TEXT("graph_path"),Graph->GetPathName());
    Result->SetStringField(TEXT("layout_strategy"),TEXT("state_machine_native_avoidance"));Result->SetStringField(TEXT("formatter_used"),TEXT("monolith"));
    Result->SetStringField(TEXT("size_source"),UseLive ? TEXT("live_native_widgets"):TEXT("isolated_native_widgets"));Result->SetStringField(TEXT("write_owner"),TEXT("game_thread"));
    Result->SetBoolField(TEXT("dry_run"),DryRun);Result->SetBoolField(TEXT("supplied_state_positions"),HasSupplied);
    Result->SetBoolField(TEXT("writes_transition_coordinates"),false);Result->SetBoolField(TEXT("writes_comment_sizes"),false);
    Result->SetNumberField(TEXT("nodes_repositioned"),Moves);Result->SetNumberField(TEXT("total_nodes"),Graph->Nodes.Num());
    Result->SetNumberField(TEXT("state_and_entry_count"),StateNodes.Num());Result->SetNumberField(TEXT("transition_count"),TransitionNodes.Num());
    Result->SetArrayField(TEXT("positions"),Positions);Result->SetArrayField(TEXT("node_sizes"),NodeSizes);
    Result->SetObjectField(TEXT("geometry_before"),QualityJson(Before));Result->SetObjectField(TEXT("geometry_after"),QualityJson(After));
    return FMonolithActionResult::Success(Result);
}
}
