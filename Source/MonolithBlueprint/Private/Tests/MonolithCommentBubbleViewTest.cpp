#if WITH_DEV_AUTOMATION_TESTS
#include "../MonolithBlueprintCommentView.h"
#include "MonolithToolRegistry.h"
#include "Misc/AutomationTest.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditor.h"
#include "Layout/Children.h"
#include "Layout/Geometry.h"
#include "SGraphNode.h"
#include "SGraphPanel.h"

namespace
{
struct FCommentFixture
{
    UBlueprint* BP;
    UEdGraph* Graph;
    UEdGraphNode* Trace;
    UEdGraphNode* Manual;
    TSharedPtr<SGraphEditor> Editor;
    TSharedPtr<SGraphNode> TraceView;
    TSharedPtr<SGraphNode> ManualView;

    FCommentFixture()
    {
        BP=NewObject<UBlueprint>(GetTransientPackage(),NAME_None,RF_Transactional);
        Graph=NewObject<UEdGraph>(BP,TEXT("GenericCommentView"),RF_Transactional);
        Graph->Schema=UEdGraphSchema_K2::StaticClass();BP->UbergraphPages.Add(Graph);
        Trace=NewObject<UEdGraphNode>(Graph,NAME_None,RF_Transactional);
        Trace->CreateNewGuid();Trace->NodeComment=TEXT("Trace: source item");
        Trace->bCommentBubbleVisible=true;Trace->bCommentBubblePinned=true;
        Trace->NodePosX=123;Trace->NodePosY=456;
        Trace->CreatePin(EGPD_Output,UEdGraphSchema_K2::PC_Boolean,TEXT("Out"));
        Graph->AddNode(Trace,false,false);
        Manual=NewObject<UEdGraphNode>(Graph,NAME_None,RF_Transactional);
        Manual->CreateNewGuid();Manual->NodeComment=TEXT("User explanation");
        Manual->bCommentBubbleVisible=false;Manual->bCommentBubblePinned=false;
        Manual->CreatePin(EGPD_Input,UEdGraphSchema_K2::PC_Boolean,TEXT("In"));
        Manual->Pins[0]->DefaultValue=TEXT("true");
        Graph->AddNode(Manual,false,false);
        Trace->Pins[0]->MakeLinkTo(Manual->Pins[0]);
        // A view-only mask must also work when the graph is read-only (PIE).
        Editor=SNew(SGraphEditor).GraphToEdit(Graph).IsEditable(false);
        Editor->GetGraphPanel()->Update();
        TraceView=Editor->GetGraphPanel()->GetNodeWidgetFromGuid(Trace->NodeGuid);
        ManualView=Editor->GetGraphPanel()->GetNodeWidgetFromGuid(Manual->NodeGuid);
    }

    TSharedRef<SWidget> Bubble(const TSharedPtr<SGraphNode>& Node) const
    {
        return Node->GetSlot(ENodeZone::TopCenter)->GetWidget();
    }
    TSharedRef<SWidget> Content(const TSharedPtr<SGraphNode>& Node) const
    {
        return Bubble(Node)->GetChildren()->GetChildAt(0);
    }
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithCommentBubbleViewOnlyTest,
    "Monolith.Blueprint.CommentBubbles.ViewOnlyAndRestore",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithCommentBubbleViewOnlyTest::RunTest(const FString&)
{
    FCommentFixture F;
    if (!TestTrue(TEXT("Native node widgets exist"),F.TraceView.IsValid() && F.ManualView.IsValid())) return false;
    const auto Native=F.Bubble(F.TraceView);const auto Content=F.Content(F.TraceView);
    const auto ManualContent=F.Content(F.ManualView);
    const FGuid Guid=F.Trace->NodeGuid;
    const bool Dirty=F.BP->GetOutermost()->IsDirty();
    FMonolithCommentBubbleView View;
    View.SetHidden(true,TEXT("Trace:"));View.ApplyToWidgetTree(F.Editor.ToSharedRef());
    TestEqual(TEXT("One matching node masked"),View.GetMaskedViewCount(),1);
    TestTrue(TEXT("Native SCommentBubble stays in the node slot"),F.Bubble(F.TraceView)==Native);
    TestEqual(TEXT("Native root type retained for SGraphNode::Tick"),Native->GetType(),FName(TEXT("SCommentBubble")));
    TestTrue(TEXT("Only view content collapsed"),F.Content(F.TraceView)->GetVisibility()==EVisibility::Collapsed);
    TestTrue(TEXT("Nonmatching manual comment untouched"),F.Content(F.ManualView)==ManualContent);
    // Exercise the real native cast/tick path while the mask is installed.
    F.Trace->SetMakeCommentBubbleVisible(true);
    F.TraceView->Tick(FGeometry::MakeRoot(FVector2f(400,200),FSlateLayoutTransform()),0,0);
    View.SetHidden(false);
    TestTrue(TEXT("Exact original content restored"),F.Content(F.TraceView)==Content);
    TestEqual(TEXT("No masked views after show"),View.GetMaskedViewCount(),0);
    TestEqual(TEXT("Comment text preserved"),F.Trace->NodeComment,FString(TEXT("Trace: source item")));
    TestTrue(TEXT("Native expanded flag preserved"),F.Trace->bCommentBubbleVisible);
    TestTrue(TEXT("Native pin/scaling flag preserved"),F.Trace->bCommentBubblePinned);
    TestFalse(TEXT("Native collapsed comment not forced open"),F.Manual->bCommentBubbleVisible);
    TestEqual(TEXT("GUID unchanged"),F.Trace->NodeGuid,Guid);
    TestEqual(TEXT("X unchanged"),F.Trace->NodePosX,123);
    TestEqual(TEXT("Y unchanged"),F.Trace->NodePosY,456);
    TestEqual(TEXT("Node array count unchanged"),F.Graph->Nodes.Num(),2);
    TestTrue(TEXT("Node array order unchanged"),F.Graph->Nodes[0]==F.Trace && F.Graph->Nodes[1]==F.Manual);
    TestTrue(TEXT("Real pin connection unchanged"),F.Trace->Pins[0]->LinkedTo.Num()==1 && F.Trace->Pins[0]->LinkedTo[0]==F.Manual->Pins[0]);
    TestEqual(TEXT("Pin default unchanged"),F.Manual->Pins[0]->DefaultValue,FString(TEXT("true")));
    TestEqual(TEXT("Package dirty state unchanged"),F.BP->GetOutermost()->IsDirty(),Dirty);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithCommentBubbleRebuildTest,
    "Monolith.Blueprint.CommentBubbles.RebuiltViewsAndFilter",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithCommentBubbleRebuildTest::RunTest(const FString&)
{
    FCommentFixture F;
    FMonolithCommentBubbleView View;
    View.SetHidden(true,TEXT("Trace:"));View.ApplyToGraphPanel(*F.Editor->GetGraphPanel());
    F.TraceView->UpdateGraphNode();
    const auto Rebuilt=F.Content(F.TraceView);
    View.ApplyToGraphPanel(*F.Editor->GetGraphPanel());
    View.ApplyToGraphPanel(*F.Editor->GetGraphPanel());
    TestEqual(TEXT("Rebuilt view masked once"),View.GetMaskedViewCount(),1);
    TestTrue(TEXT("Rebuilt content masked"),F.Content(F.TraceView)!=Rebuilt);
    View.SetHidden(true,TEXT("trace:"));View.ApplyToGraphPanel(*F.Editor->GetGraphPanel());
    TestEqual(TEXT("Prefix match is case sensitive"),View.GetMaskedViewCount(),0);
    TestTrue(TEXT("Filter replacement restores original rebuilt content"),F.Content(F.TraceView)==Rebuilt);
    View.SetHidden(true);
    // Simulate a graph opened after hide, with a separate transient BP.
    FCommentFixture NewlyOpened;
    const auto NewContent=NewlyOpened.Content(NewlyOpened.TraceView);
    View.ApplyToWidgetTree(NewlyOpened.Editor.ToSharedRef());
    TestEqual(TEXT("New graph receives editor-session policy"),View.GetMaskedViewCount(),2);
    View.SetHidden(false);
    TestTrue(TEXT("New graph exact original restored"),NewlyOpened.Content(NewlyOpened.TraceView)==NewContent);
    TestFalse(TEXT("Closed native comments remain closed"),NewlyOpened.Manual->bCommentBubbleVisible);
    {
        FMonolithCommentBubbleView Scoped;
        Scoped.SetHidden(true);Scoped.ApplyToWidgetTree(NewlyOpened.Editor.ToSharedRef());
        TestEqual(TEXT("Scoped controller masks native comments"),Scoped.GetMaskedViewCount(),2);
    }
    TestTrue(TEXT("Controller destruction restores original content"),NewlyOpened.Content(NewlyOpened.TraceView)==NewContent);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithCommentBubbleCommandTest,
    "Monolith.Blueprint.CommentBubbles.CommandValidation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithCommentBubbleCommandTest::RunTest(const FString&)
{
    const auto StatusParams=MakeShared<FJsonObject>();
    StatusParams->SetStringField(TEXT("mode"),TEXT("status"));
    const auto Before=FMonolithBlueprintCommentView::Handle(StatusParams);
    if (!TestTrue(TEXT("Session status is available"),Before.bSuccess)) return false;
    auto Invalid=MakeShared<FJsonObject>();Invalid->SetStringField(TEXT("mode"),TEXT("delete"));
    TestFalse(TEXT("Invalid mode rejected"),FMonolithBlueprintCommentView::Handle(Invalid).bSuccess);
    Invalid->SetStringField(TEXT("mode"),TEXT("show"));Invalid->SetStringField(TEXT("text_prefix"),TEXT("unused"));
    TestFalse(TEXT("Ambiguous filter on show rejected"),FMonolithBlueprintCommentView::Handle(Invalid).bSuccess);
    const auto After=FMonolithBlueprintCommentView::Handle(StatusParams);
    TestEqual(TEXT("Rejected commands preserve mode"),Before.Result->GetBoolField(TEXT("hidden")),After.Result->GetBoolField(TEXT("hidden")));
    TestEqual(TEXT("Rejected commands preserve prefix"),Before.Result->GetStringField(TEXT("text_prefix")),After.Result->GetStringField(TEXT("text_prefix")));
    TestFalse(TEXT("No asset data writes"),After.Result->GetBoolField(TEXT("writes_asset_data")));
    return true;
}
#endif
