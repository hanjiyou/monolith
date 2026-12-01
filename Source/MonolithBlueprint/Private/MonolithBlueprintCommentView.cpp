#include "MonolithBlueprintCommentView.h"
#include "MonolithParamSchema.h"
#include "MonolithToolRegistry.h"
#include "Containers/Ticker.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraphNode_Comment.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Layout/Children.h"
#include "Misc/OutputDevice.h"
#include "SGraphNode.h"
#include "SGraphPanel.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"

namespace
{
FSlotBase* BubbleContentSlot(const TSharedRef<SWidget>& Bubble)
{
    if (Bubble->GetType()!=FName(TEXT("SCommentBubble"))) return nullptr;
    FChildren* Children=Bubble->GetChildren();
    if (!Children || Children->Num()!=1) return nullptr;
    // FChildren exposes slots as const references even on a mutable widget.
    // AttachWidget is the public mutable FSlotBase operation; no private
    // widget members, UObject fields or engine implementation are changed.
    return &const_cast<FSlotBase&>(Children->GetSlotAt(0));
}
}

FMonolithCommentBubbleView::~FMonolithCommentBubbleView()
{
    RestoreAll();
}

void FMonolithCommentBubbleView::SetHidden(bool bInHidden, const FString& InTextPrefix)
{
    // Restore the exact original widget before replacing a filter. Native
    // visibility bindings, bubble contents and graph-slot attributes survive.
    RestoreAll();
    bHidden = bInHidden;
    TextPrefix = bHidden ? InTextPrefix : FString();
}

void FMonolithCommentBubbleView::Restore(FMask& Mask)
{
    const auto Node = Mask.Node.Pin();
    const auto Bubble = Mask.Bubble.Pin();
    const auto Original = Mask.Original.Pin();
    const auto Wrapper = Mask.Wrapper.Pin();
    if (!Node || !Bubble || !Original || !Wrapper) return;
    auto* NodeSlot = Node->GetSlot(ENodeZone::TopCenter);
    // UpdateGraphNode may already have replaced the slot. Never overwrite a
    // newer native widget with an old view retained by another editor object.
    if (!NodeSlot || NodeSlot->GetWidget()!=Bubble) return;
    auto* Slot=BubbleContentSlot(Bubble.ToSharedRef());
    if (!Slot || Slot->GetWidget()!=Wrapper) return;
    Slot->DetachWidget();
    Wrapper->SetContent(SNullWidget::NullWidget);
    Slot->AttachWidget(Original.ToSharedRef());
}

void FMonolithCommentBubbleView::RestoreAll()
{
    for (auto& Pair : Masks) Restore(Pair.Value);
    Masks.Empty();
}

void FMonolithCommentBubbleView::MaskNode(const TSharedRef<SGraphNode>& Node)
{
    UEdGraphNode* Object = Node->GetNodeObj();
    const bool Matches=Object && !Object->IsA<UEdGraphNode_Comment>() && !Object->NodeComment.IsEmpty() &&
        (TextPrefix.IsEmpty() || Object->NodeComment.StartsWith(TextPrefix, ESearchCase::CaseSensitive));
    if (!Matches)
    {
        if (FMask* Existing=Masks.Find(&Node.Get()))
        {Restore(*Existing);Masks.Remove(&Node.Get());}
        return;
    }
    auto* NodeSlot = Node->GetSlot(ENodeZone::TopCenter);
    if (!NodeSlot) return;
    const auto Bubble=NodeSlot->GetWidget();
    auto* Slot=BubbleContentSlot(Bubble);
    if (!Slot) return;
    if (FMask* Existing = Masks.Find(&Node.Get()))
    {
        if (Existing->Bubble.Pin()==Bubble && Existing->Wrapper.Pin()==Slot->GetWidget()) return;
        Masks.Remove(&Node.Get());
    }
    const auto Original = Slot->GetWidget();
    Slot->DetachWidget();
    // Keep the native SCommentBubble in the graph slot: SGraphNode::Tick
    // expects that exact type. Mask only its content, preserving the native
    // root, visibility bindings and bCommentBubbleVisible/bPinned flags.
    const TSharedRef<SBox> Wrapper = SNew(SBox).Visibility(EVisibility::Collapsed)[Original];
    Slot->AttachWidget(Wrapper);
    Masks.Add(&Node.Get(), FMask{Node, Bubble, Original, Wrapper});
}

void FMonolithCommentBubbleView::ApplyToGraphPanel(SGraphPanel& Panel)
{
    if (!bHidden) return;
    UEdGraph* Graph = Panel.GetGraphObj();
    if (!Graph) return;
    ++LastPanelCount;
    for (UEdGraphNode* Node : Graph->Nodes)
        if (Node)
            if (const auto View = Panel.GetNodeWidgetFromGuid(Node->NodeGuid)) MaskNode(View.ToSharedRef());
}

void FMonolithCommentBubbleView::ApplyToWidgetTree(const TSharedRef<SWidget>& Root)
{
    if (!bHidden) return;
    TArray<TSharedRef<SWidget>> Pending{Root};
    TSet<const SWidget*> Visited;
    while (!Pending.IsEmpty())
    {
        const auto Widget = Pending.Pop(EAllowShrinking::No);
        if (Visited.Contains(&Widget.Get())) continue;
        Visited.Add(&Widget.Get());
        if (Widget->GetType() == FName(TEXT("SGraphPanel")))
        {
            ApplyToGraphPanel(StaticCastSharedRef<SGraphPanel>(Widget).Get());
            continue;
        }
        if (FChildren* Children = Widget->GetChildren())
            for (int32 I=0; I<Children->Num(); ++I) Pending.Add(Children->GetChildAt(I));
    }
}

void FMonolithCommentBubbleView::RefreshOpenWindows()
{
    if (!bHidden || !FSlateApplication::IsInitialized()) return;
    LastPanelCount = 0;
    for (auto It=Masks.CreateIterator(); It; ++It)
        if (!It.Value().Node.IsValid() || !It.Value().Wrapper.IsValid()) It.RemoveCurrent();
    TArray<TSharedRef<SWindow>> Windows = FSlateApplication::Get().GetTopLevelWindows();
    TSet<const SWindow*> Seen;
    while (!Windows.IsEmpty())
    {
        const auto Window = Windows.Pop(EAllowShrinking::No);
        if (Seen.Contains(&Window.Get())) continue;
        Seen.Add(&Window.Get());
        ApplyToWidgetTree(Window);
        Windows.Append(Window->GetChildWindows());
    }
}

int32 FMonolithCommentBubbleView::GetMaskedViewCount() const
{
    int32 Count = 0;
    for (const auto& Pair : Masks)
    {
        const auto Node=Pair.Value.Node.Pin();
        const auto Bubble=Pair.Value.Bubble.Pin();
        const auto Wrapper=Pair.Value.Wrapper.Pin();
        if (Node && Bubble && Wrapper)
        {
            const auto* NodeSlot = Node->GetSlot(ENodeZone::TopCenter);
            if (!NodeSlot || NodeSlot->GetWidget() != Bubble) continue;
            if (auto* Slot = BubbleContentSlot(Bubble.ToSharedRef()))
                Count += Slot->GetWidget() == Wrapper;
        }
    }
    return Count;
}

namespace
{
TUniquePtr<FMonolithCommentBubbleView> GCommentBubbleView;
TUniquePtr<FAutoConsoleCommand> ConsoleCommand;
FTSTicker::FDelegateHandle RefreshTicker;

void SyncTicker()
{
    if (!GCommentBubbleView || !GCommentBubbleView->IsHidden())
    {
        if (RefreshTicker.IsValid()) FTSTicker::GetCoreTicker().RemoveTicker(RefreshTicker);
        RefreshTicker.Reset();
    }
    else if (!RefreshTicker.IsValid())
        RefreshTicker=FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
        {
            if (!GCommentBubbleView || !GCommentBubbleView->IsHidden()) return false;
            GCommentBubbleView->RefreshOpenWindows();
            return true;
        }), .25f);
}
}

FMonolithActionResult FMonolithBlueprintCommentView::Handle(const TSharedPtr<FJsonObject>& Params)
{
    if (!IsInGameThread()) return FMonolithActionResult::Error(TEXT("Comment views must run on the game thread."));
    if (!GCommentBubbleView) return FMonolithActionResult::Error(TEXT("Comment view controller is unavailable."));
    FString Mode=TEXT("status"), Prefix;
    Params->TryGetStringField(TEXT("mode"),Mode);
    Params->TryGetStringField(TEXT("text_prefix"),Prefix);
    Mode.ToLowerInline();
    if (Mode!=TEXT("hide") && Mode!=TEXT("show") && Mode!=TEXT("toggle") && Mode!=TEXT("status"))
        return FMonolithActionResult::Error(TEXT("mode must be hide, show, toggle, or status."));
    if (!Prefix.IsEmpty() && (Mode==TEXT("show") || Mode==TEXT("status")))
        return FMonolithActionResult::Error(TEXT("text_prefix is only valid with hide or toggle."));
    if (Mode!=TEXT("status"))
    {
        if (!FSlateApplication::IsInitialized()) return FMonolithActionResult::Error(TEXT("Interactive Slate editor is required."));
        const bool Hidden=Mode==TEXT("hide") || (Mode==TEXT("toggle") && !GCommentBubbleView->IsHidden());
        GCommentBubbleView->SetHidden(Hidden,Prefix);
        GCommentBubbleView->RefreshOpenWindows();
        SyncTicker();
    }
    auto Result=MakeShared<FJsonObject>();
    Result->SetBoolField(TEXT("hidden"),GCommentBubbleView->IsHidden());
    Result->SetStringField(TEXT("text_prefix"),GCommentBubbleView->GetTextPrefix());
    Result->SetStringField(TEXT("scope"),TEXT("editor_session_open_graph_views"));
    Result->SetNumberField(TEXT("masked_views"),GCommentBubbleView->GetMaskedViewCount());
    Result->SetNumberField(TEXT("panels_seen_last_scan"),GCommentBubbleView->GetLastPanelCount());
    Result->SetBoolField(TEXT("writes_asset_data"),false);
    Result->SetBoolField(TEXT("changes_node_comment_or_flags"),false);
    return FMonolithActionResult::Success(Result);
}

void FMonolithBlueprintCommentView::Startup(FMonolithToolRegistry& Registry)
{
    GCommentBubbleView=MakeUnique<FMonolithCommentBubbleView>();
    Registry.RegisterAction(TEXT("blueprint"),TEXT("comment_bubbles"),
        TEXT("View-only hide/show/toggle of node comment bubbles across open graph editors. "
             "No asset loading, node flag edits, dirty packages, compilation or saves. "
             "Show restores each node's native comment preference; comment boxes are untouched. "
             "Session-only; new/rebuilt graph views are updated automatically."),
        FMonolithActionHandler::CreateStatic(&Handle),
        FParamSchemaBuilder().Optional(TEXT("mode"),TEXT("string"),TEXT("hide, show, toggle, or status"),TEXT("status"))
        .Optional(TEXT("text_prefix"),TEXT("string"),TEXT("Optional case-sensitive comment prefix for hide/toggle; omitted matches all nonempty node comments"))
        .Build());
    if (!IsRunningCommandlet())
        ConsoleCommand=MakeUnique<FAutoConsoleCommand>(TEXT("Monolith.CommentBubbles"),
            TEXT("View-only node comments: hide|show|toggle|status [optional quoted text prefix]. No project or asset changes."),
            FConsoleCommandWithArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args,FOutputDevice& Output)
            {
                if (Args.Num()>2) {Output.Log(TEXT("Usage: Monolith.CommentBubbles hide|show|toggle|status [text_prefix]"));return;}
                auto Params=MakeShared<FJsonObject>();
                Params->SetStringField(TEXT("mode"),Args.IsEmpty()?TEXT("status"):Args[0]);
                if (Args.Num()>1) Params->SetStringField(TEXT("text_prefix"),Args[1]);
                const auto Result=Handle(Params);
                if (!Result.bSuccess) {Output.Log(*Result.ErrorMessage);return;}
                FString Json;
                const auto Writer=TJsonWriterFactory<>::Create(&Json);
                FJsonSerializer::Serialize(Result.Result.ToSharedRef(),Writer);
                Output.Log(*Json);
            }));
}

void FMonolithBlueprintCommentView::Shutdown()
{
    if (RefreshTicker.IsValid()) FTSTicker::GetCoreTicker().RemoveTicker(RefreshTicker);
    RefreshTicker.Reset();
    ConsoleCommand.Reset();
    GCommentBubbleView.Reset(); // Restores original widgets without asset writes.
}
