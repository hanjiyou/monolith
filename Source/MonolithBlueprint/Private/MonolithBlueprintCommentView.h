#pragma once

#include "CoreMinimal.h"

class FMonolithToolRegistry;
struct FMonolithActionResult;
class FJsonObject;
class SBox;
class SGraphNode;
class SGraphPanel;
class SWidget;

/** A view-only mask. Never changes UEdGraphNode or package data. */
class FMonolithCommentBubbleView
{
public:
    ~FMonolithCommentBubbleView();
    void SetHidden(bool bInHidden, const FString& InTextPrefix = FString());
    void ApplyToGraphPanel(SGraphPanel& Panel);
    void ApplyToWidgetTree(const TSharedRef<SWidget>& Root);
    void RefreshOpenWindows();
    void RestoreAll();
    bool IsHidden() const { return bHidden; }
    const FString& GetTextPrefix() const { return TextPrefix; }
    int32 GetMaskedViewCount() const;
    int32 GetLastPanelCount() const { return LastPanelCount; }

private:
    struct FMask
    {
        TWeakPtr<SGraphNode> Node;
        TWeakPtr<SWidget> Bubble;
        TWeakPtr<SWidget> Original;
        TWeakPtr<SBox> Wrapper;
    };
    void MaskNode(const TSharedRef<SGraphNode>& Node);
    static void Restore(FMask& Mask);
    bool bHidden = false;
    FString TextPrefix;
    TMap<const SGraphNode*, FMask> Masks;
    int32 LastPanelCount = 0;
};

/** Console and MCP entry points, owned by the Monolith Blueprint module. */
class FMonolithBlueprintCommentView
{
public:
    static void Startup(FMonolithToolRegistry& Registry);
    static void Shutdown();
    static FMonolithActionResult Handle(const TSharedPtr<FJsonObject>& Params);
};
