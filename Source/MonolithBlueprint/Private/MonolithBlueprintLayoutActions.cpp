#include "MonolithBlueprintLayoutActions.h"
#include "MonolithBlueprintInternal.h"
#include "MonolithJsonUtils.h"
#include "MonolithParamSchema.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_Knot.h"
#include "K2Node.h"
#include "K2Node_Event.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_FunctionEntry.h"
#include "Modules/ModuleManager.h"
#include "IMonolithGraphFormatter.h"
#include "MonolithBlueprintNodeGeometry.h"
#include "ScopedTransaction.h"
#include "BlueprintEditorModule.h"
#include "GraphEditor.h"
#include "SGraphPanel.h"
#include "SGraphNode.h"
#include "SGraphPin.h"
#include "Layout/ArrangedWidget.h"
#include "Layout/ArrangedChildren.h"
#include "MonolithDataflowLayout.h"
#include "MonolithNativeStateMachineLayout.h"
#include "Framework/Application/SlateApplication.h"
#include "Async/Async.h"
#include "Misc/ScopeExit.h"
#include "RigVMCore/RigVMExecuteContext.h"
#include "EdGraph/RigVMEdGraph.h"
#include "EdGraph/RigVMEdGraphNode.h"
#include "RigVMModel/RigVMController.h"
#include "RigVMModel/RigVMGraph.h"
#include "RigVMModel/RigVMLink.h"
#include "RigVMModel/Nodes/RigVMCommentNode.h"
#include "RigVMModel/Nodes/RigVMRerouteNode.h"
#include "RigVMEditorAsset.h"
#include <atomic>
#include <chrono>

// ============================================================================
//  Registration
// ============================================================================

void FMonolithBlueprintLayoutActions::RegisterActions(FMonolithToolRegistry& Registry)
{
	Registry.RegisterAction(TEXT("blueprint"), TEXT("open_graph"),
		TEXT("Open and focus a Blueprint graph for visual review; does not change graph contents."),
		FMonolithActionHandler::CreateLambda([](const TSharedPtr<FJsonObject>& Params)
		{
			FString AssetPath, Name, Path;
			UBlueprint* BP = MonolithBlueprintInternal::LoadBlueprintFromParams(Params, AssetPath);
			if (!BP) return FMonolithActionResult::Error(TEXT("Blueprint not found."));
			Params->TryGetStringField(TEXT("graph_name"), Name);
			Params->TryGetStringField(TEXT("graph_path"), Path);
			if (Name.IsEmpty() && Path.IsEmpty()) return FMonolithActionResult::Error(TEXT("Specify graph_name or graph_path."));
			TArray<UEdGraph*> Graphs;
			BP->GetAllGraphs(Graphs);
			UEdGraph* Found = nullptr;
			for (UEdGraph* G : Graphs)
			{
				if (!G || !(Path.IsEmpty() ? G->GetName() == Name : G->GetPathName() == Path)) continue;
				if (Found && Found != G) return FMonolithActionResult::Error(TEXT("Ambiguous name; specify graph_path."));
				Found = G;
			}
			if (!Found) return FMonolithActionResult::Error(TEXT("Graph not found."));
			bool bResetDocumentHistory = false;
			Params->TryGetBoolField(TEXT("reset_document_history"), bResetDocumentHistory);
			if (bResetDocumentHistory)
			{
				// Explicit recovery of editor tab history only; graph contents are untouched.
				BP->LastEditedDocuments.Empty();
				BP->LastEditedDocuments.Add(Found);
			}
			FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(Found);
			auto Result = MakeShared<FJsonObject>();
			Result->SetStringField(TEXT("graph_path"), Found->GetPathName());
			Result->SetBoolField(TEXT("opened"), true);
			return FMonolithActionResult::Success(Result);
		}),
		FParamSchemaBuilder().RequiredAssetPath(TEXT("asset_path"), TEXT("Blueprint asset path"))
		.Optional(TEXT("graph_name"), TEXT("string"), TEXT("Unique graph name"))
		.Optional(TEXT("graph_path"), TEXT("string"), TEXT("Exact nested graph object path"))
		.Optional(TEXT("reset_document_history"), TEXT("boolean"), TEXT("Explicitly replace remembered graph tabs with this graph before opening; does not delete graphs"), TEXT("false"))
		.Build());

	Registry.RegisterAction(TEXT("blueprint"), TEXT("auto_layout"),
		TEXT("Auto-layout nodes in a Blueprint graph using a modified Sugiyama algorithm. "
			"Produces clean left-to-right flow: events on left, exec chain flows right, data feeders positioned left of consumers. "
			"Supports full, new-only, and selected-node modes."),
		FMonolithActionHandler::CreateStatic(&HandleAutoLayout),
		FParamSchemaBuilder()
			.RequiredAssetPath(TEXT("asset_path"), TEXT("Blueprint asset path"))
			.Optional(TEXT("graph_name"), TEXT("string"), TEXT("Graph name (default: EventGraph); ambiguous names fail"))
			.Optional(TEXT("graph_path"), TEXT("string"), TEXT("Exact graph object path, including nested graphs"))
			.Optional(TEXT("all_graphs"), TEXT("boolean"), TEXT("Process every graph, including animation states and transition rules"), TEXT("false"))
			.Optional(TEXT("graph_paths"), TEXT("array"), TEXT("Batch of exact graph paths; excludes all_graphs and single-graph selectors"))
			.Optional(TEXT("jobs"), TEXT("integer"), TEXT("Pure layout compute workers for a graph batch, 1-16; graph access and writes stay on the game thread"), TEXT("4"))
			.Optional(TEXT("preserve_state_machines"), TEXT("boolean"), TEXT("Include state-machine containers in coverage but retain their existing coordinates"), TEXT("false"))
			.Optional(TEXT("state_machine_layout"), TEXT("string"), TEXT("legacy (default), or native_avoidance: single animation state-machine graph, isolated native widget sizes, only state/entry coordinate writes"), TEXT("legacy"))
			.Optional(TEXT("state_positions"), TEXT("array"), TEXT("native_avoidance only: reviewed coordinates for every state/conduit/entry, each {node_guid,x,y}; omit for automatic collision avoidance"))
			.Optional(TEXT("dry_run"), TEXT("boolean"), TEXT("Return proposed coordinates without modifying assets; built-in formatter only"), TEXT("false"))
			.Optional(TEXT("size_source"), TEXT("string"), TEXT("estimated (headless) or widget (detached Slate graph at 1:1, no asset preview; fail if unavailable)"), TEXT("estimated"))
			.Optional(TEXT("horizontal_spacing"), TEXT("integer"), TEXT("Horizontal spacing between layers in pixels"), TEXT("350"))
			.Optional(TEXT("vertical_spacing"), TEXT("integer"), TEXT("Vertical spacing between nodes in pixels"), TEXT("80"))
			.Optional(TEXT("layout_mode"), TEXT("string"), TEXT("Layout mode: 'all' (default, lays out every node), 'new_only' (moves only nodes at 0,0 or piled on top of another node, leaving hand-placed nodes alone — note that add_node's cascading default placement lands nodes in clear space, so those are NOT candidates; use 'all' to fold new nodes into the flow), 'selected' (only node_ids)"), TEXT("all"))
			.Optional(TEXT("node_ids"), TEXT("array"), TEXT("Array of node IDs to layout (for 'selected' mode)"))
			.Optional(TEXT("formatter"), TEXT("string"), TEXT("Formatter: 'auto' (default, prefers Blueprint Assist if available), 'blueprint_assist' (BA only, fails if unavailable), or 'monolith' (built-in Sugiyama)"), TEXT("auto"))
			.Optional(TEXT("max_width"), TEXT("number"), TEXT("Target maximum canvas width in pixels for automatic multi-row wrapping (0 = disabled, classic single horizontal strip)"), TEXT("0"))
			.Optional(TEXT("wrap_mode"), TEXT("string"), TEXT("Multi-row wrapping strategy when max_width > 0: 'auto' (group by non-overlapping comment regions if >=2 exist, else topological/execution chunks), 'comments' (group by comment boxes), 'chunks' (topological/execution chunks), or 'none'"), TEXT("auto"))
			.Optional(TEXT("row_spacing"), TEXT("integer"), TEXT("Vertical gap in pixels between wrapped rows when max_width > 0"), TEXT("120"))
			.Optional(TEXT("region_spacing"), TEXT("integer"), TEXT("Horizontal gap in pixels between regions placed side-by-side in the same row when max_width > 0"), TEXT("120"))
			.Optional(TEXT("regions"), TEXT("array"), TEXT("Optional explicit semantic regions [{title, color, font_size, comment_node, nodes:[...]}] for single-graph layout_mode='all'; groups nodes, wraps across rows, and creates/updates matching comment boxes"))
			.Optional(TEXT("banner"), TEXT("object"), TEXT("Optional top overview comment banner {title, color, font_size, comment_node} (or plain string) placed above Row 1"))
			.Optional(TEXT("replace_existing_comments"), TEXT("boolean"), TEXT("When true with regions or banner, removes unreferenced existing comment nodes before creating new semantic comment boxes"), TEXT("false"))
			.Optional(TEXT("route_cross_row_wires"), TEXT("boolean"), TEXT("When true on a multi-row wrapped layout, automatically inserts pin-aligned corridor reroute nodes (RigVMRerouteNode / K2Node_Knot) along inter-row gutters so cross-row wires stay orthogonal and never slice through blocks"), TEXT("false"))
			.Build());
}

// ============================================================================
//  Internal types and helpers
// ============================================================================

namespace
{
	// Only the game thread populates the capture. Worker lambdas receive the
	// independent STL input vector, never this context or any graph/node object.
	struct FPureLayoutInput
	{
		std::vector<MonolithDataflowLayout::Node> Nodes;
		std::vector<MonolithDataflowLayout::Edge> Edges;
		double Horizontal = 350, Vertical = 80;
		bool bUseWrapped = false;
		MonolithDataflowLayout::WrappedConfig WrapCfg;
		std::vector<std::vector<int>> ExplicitRegions;
		int32 TopYOffset = 50;
	};
	struct FLayoutBatchCapture
	{
		std::vector<FPureLayoutInput> Inputs;
		TArray<FString> GraphPaths;
	};
	thread_local FLayoutBatchCapture* GLayoutBatchCapture = nullptr;

	struct FCommentRectTarget
	{
		int32 X = 0;
		int32 Y = 0;
		int32 Width = 0;
		int32 Height = 0;
		bool bUpdateText = false;
		FString Title;
		bool bUpdateColor = false;
		FLinearColor Color = FLinearColor(0.20f, 0.30f, 0.45f, 1.0f);
		int32 FontSize = 18;
	};

	struct FNewCommentSpec
	{
		FString DesiredName;
		FString Title;
		int32 X = 0;
		int32 Y = 0;
		int32 Width = 400;
		int32 Height = 300;
		FLinearColor Color = FLinearColor(0.20f, 0.30f, 0.45f, 1.0f);
		int32 FontSize = 18;
	};

	struct FExplicitRegionSpec
	{
		FString Title;
		FString CommentNodeName;
		FLinearColor Color = FLinearColor(0.20f, 0.30f, 0.45f, 1.0f);
		bool bHasColor = false;
		int32 FontSize = 18;
		TArray<FString> NodeKeys;
		TArray<int32> NodeIndices;
	};

	struct FBannerSpec
	{
		bool bPresent = false;
		FString Title;
		FString CommentNodeName;
		FLinearColor Color = FLinearColor(0.16f, 0.22f, 0.30f, 1.0f);
		bool bHasColor = false;
		int32 FontSize = 18;
	};

	FLinearColor GetDefaultRegionColor(int32 Index)
	{
		static const FLinearColor Palette[] = {
			FLinearColor(0.18f, 0.34f, 0.56f, 1.0f), // slate blue
			FLinearColor(0.16f, 0.44f, 0.48f, 1.0f), // teal
			FLinearColor(0.56f, 0.40f, 0.16f, 1.0f), // warm amber
			FLinearColor(0.22f, 0.46f, 0.30f, 1.0f), // sage green
			FLinearColor(0.40f, 0.28f, 0.54f, 1.0f), // muted lavender
			FLinearColor(0.54f, 0.26f, 0.28f, 1.0f), // soft coral
		};
		return Palette[FMath::Abs(Index) % UE_ARRAY_COUNT(Palette)];
	}

	bool ParseLinearColorArray(const TArray<TSharedPtr<FJsonValue>>& Arr, FLinearColor& OutColor)
	{
		if (Arr.Num() != 3 && Arr.Num() != 4) return false;
		double Vals[4] = {0.0, 0.0, 0.0, 1.0};
		for (int32 I = 0; I < Arr.Num(); ++I)
		{
			if (!Arr[I].IsValid() || !Arr[I]->TryGetNumber(Vals[I])) return false;
		}
		OutColor = FLinearColor(
			FMath::Clamp(static_cast<float>(Vals[0]), 0.0f, 1.0f),
			FMath::Clamp(static_cast<float>(Vals[1]), 0.0f, 1.0f),
			FMath::Clamp(static_cast<float>(Vals[2]), 0.0f, 1.0f),
			FMath::Clamp(static_cast<float>(Vals[3]), 0.0f, 1.0f));
		return true;
	}

	static const TCHAR* CorridorReroutePrefix = TEXT("MonolithWrapRoute_");
	static const TCHAR* CorridorRerouteCommentTag = TEXT("MonolithWrapRoute");

	bool IsManagedCorridorReroute(const UEdGraphNode* Node)
	{
		if (!Node) return false;
		if (const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node))
		{
			return Knot->GetName().StartsWith(CorridorReroutePrefix) || Knot->NodeComment == CorridorRerouteCommentTag;
		}
		if (const URigVMEdGraphNode* RigEdNode = Cast<URigVMEdGraphNode>(Node))
		{
			if (Cast<URigVMRerouteNode>(RigEdNode->GetModelNode()))
			{
				return RigEdNode->GetModelNodeName().ToString().StartsWith(CorridorReroutePrefix)
					|| RigEdNode->GetName().StartsWith(CorridorReroutePrefix);
			}
		}
		return false;
	}

	bool IsManagedRigVMModelReroute(const URigVMNode* ModelNode)
	{
		return Cast<URigVMRerouteNode>(ModelNode) != nullptr
			&& ModelNode->GetName().StartsWith(CorridorReroutePrefix);
	}

	struct FCorridorRouteSpec
	{
		FString RouteKey;
		UEdGraphPin* SrcEdPin = nullptr;
		UEdGraphPin* DstEdPin = nullptr;
		FString SrcModelPinPath;
		FString DstModelPinPath;
		FString SrcNodeName;
		FString DstNodeName;
		int32 SrcRow = 0;
		int32 DstRow = 0;
		bool bIsExec = false;
		TArray<FVector2D> Waypoints;
	};

	void ApplyRigVMCorridorRoutes(
		URigVMController* Controller,
		URigVMGraph* Model,
		const TArray<FCorridorRouteSpec>& PlannedRoutes,
		int32& OutCreated,
		int32& OutRemoved)
	{
		OutCreated = 0;
		OutRemoved = 0;
		if (!Controller || !Model) return;

		// Collect all existing managed corridor reroute nodes and extract their end-to-end chains.
		TArray<URigVMNode*> AllManaged;
		for (URigVMNode* N : Model->GetNodes())
		{
			if (IsManagedRigVMModelReroute(N)) AllManaged.Add(N);
		}

		struct FExistingRigChain
		{
			FString SrcPinPath;
			FString DstPinPath;
			TArray<FVector2D> Positions;
		};
		TArray<FExistingRigChain> ExistingChains;
		for (URigVMNode* Head : AllManaged)
		{
			FString SrcPath;
			bool bIsHead = false;
			for (URigVMLink* L : Model->GetLinks())
			{
				if (!L || !L->GetTargetPin() || L->GetTargetPin()->GetNode() != Head) continue;
				URigVMNode* PrevNode = L->GetSourcePin() ? L->GetSourcePin()->GetNode() : nullptr;
				if (PrevNode && !IsManagedRigVMModelReroute(PrevNode))
				{
					SrcPath = L->GetSourcePinPath();
					bIsHead = true;
					break;
				}
			}
			if (!bIsHead) continue;

			FExistingRigChain Chain;
			Chain.SrcPinPath = SrcPath;
			URigVMNode* Cur = Head;
			TSet<URigVMNode*> Visited;
			while (Cur && !Visited.Contains(Cur))
			{
				Visited.Add(Cur);
				Chain.Positions.Add(Cur->GetPosition());
				URigVMNode* NextManaged = nullptr;
				for (URigVMLink* L : Model->GetLinks())
				{
					if (!L || !L->GetSourcePin() || L->GetSourcePin()->GetNode() != Cur) continue;
					URigVMNode* NextNode = L->GetTargetPin() ? L->GetTargetPin()->GetNode() : nullptr;
					if (!NextNode) continue;
					if (IsManagedRigVMModelReroute(NextNode))
					{
						NextManaged = NextNode;
						break;
					}
					else
					{
						Chain.DstPinPath = L->GetTargetPinPath();
						NextManaged = nullptr;
						break;
					}
				}
				if (!Chain.DstPinPath.IsEmpty()) break;
				Cur = NextManaged;
			}
			if (!Chain.SrcPinPath.IsEmpty() && !Chain.DstPinPath.IsEmpty())
			{
				ExistingChains.Add(MoveTemp(Chain));
			}
		}

		// Check exact idempotency before mutating anything.
		int32 PlannedTotalDots = 0;
		for (const FCorridorRouteSpec& Spec : PlannedRoutes) PlannedTotalDots += Spec.Waypoints.Num();
		if (AllManaged.Num() == PlannedTotalDots && ExistingChains.Num() == PlannedRoutes.Num())
		{
			bool bAllMatch = true;
			for (const FCorridorRouteSpec& Spec : PlannedRoutes)
			{
				bool bFound = false;
				for (const FExistingRigChain& Chain : ExistingChains)
				{
					if (Chain.SrcPinPath == Spec.SrcModelPinPath && Chain.DstPinPath == Spec.DstModelPinPath
						&& Chain.Positions.Num() == Spec.Waypoints.Num())
					{
						bool bCoordsOk = true;
						for (int32 I = 0; I < Spec.Waypoints.Num(); ++I)
						{
							if (FMath::Abs(Chain.Positions[I].X - Spec.Waypoints[I].X) > 1.0
								|| FMath::Abs(Chain.Positions[I].Y - Spec.Waypoints[I].Y) > 1.0)
							{
								bCoordsOk = false;
								break;
							}
						}
						if (bCoordsOk) { bFound = true; break; }
					}
				}
				if (!bFound) { bAllMatch = false; break; }
			}
			if (bAllMatch) return;
		}

		// Collapse all existing managed corridor reroutes back to direct links.
		if (!AllManaged.IsEmpty())
		{
			TArray<FName> NamesToRemove;
			for (URigVMNode* N : AllManaged) NamesToRemove.Add(N->GetFName());
			if (Controller->RemoveNodesByName(NamesToRemove, true, false))
			{
				OutRemoved = NamesToRemove.Num();
			}
			for (const FExistingRigChain& Chain : ExistingChains)
			{
				Controller->AddLink(Chain.SrcPinPath, Chain.DstPinPath, true, false);
			}
		}

		// Insert fresh pin-aligned corridor reroute chains.
		for (const FCorridorRouteSpec& Spec : PlannedRoutes)
		{
			if (Spec.SrcModelPinPath.IsEmpty() || Spec.DstModelPinPath.IsEmpty() || Spec.Waypoints.IsEmpty()) continue;
			URigVMLink* CurLink = nullptr;
			for (URigVMLink* L : Model->GetLinks())
			{
				if (L && L->GetSourcePinPath() == Spec.SrcModelPinPath && L->GetTargetPinPath() == Spec.DstModelPinPath)
				{
					CurLink = L;
					break;
				}
			}
			if (!CurLink) continue;

			for (int32 Wi = 0; Wi < Spec.Waypoints.Num() && CurLink; ++Wi)
			{
				const FString DotName = FString::Printf(TEXT("%s_%d"), *Spec.RouteKey, Wi + 1);
				URigVMRerouteNode* Dot = Controller->AddRerouteNodeOnLink(CurLink, Spec.Waypoints[Wi], DotName, true, false);
				if (!Dot) break;
				++OutCreated;
				CurLink = nullptr;
				for (URigVMLink* L : Model->GetLinks())
				{
					if (L && L->GetSourcePin() && L->GetSourcePin()->GetNode() == Dot
						&& L->GetTargetPinPath() == Spec.DstModelPinPath)
					{
						CurLink = L;
						break;
					}
				}
			}
		}
	}

	void ApplyBlueprintCorridorRoutes(
		UEdGraph* Graph,
		const TArray<FCorridorRouteSpec>& PlannedRoutes,
		int32& OutCreated,
		int32& OutRemoved)
	{
		OutCreated = 0;
		OutRemoved = 0;
		if (!Graph) return;

		TArray<UK2Node_Knot*> AllManaged;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (IsManagedCorridorReroute(Node))
			{
				if (UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node)) AllManaged.Add(Knot);
			}
		}

		struct FExistingBpChain
		{
			UEdGraphPin* SrcPin = nullptr;
			UEdGraphPin* DstPin = nullptr;
			TArray<FVector2D> Positions;
		};
		TArray<FExistingBpChain> ExistingChains;
		for (UK2Node_Knot* Head : AllManaged)
		{
			UEdGraphPin* InPin = Head->GetInputPin();
			if (!InPin || InPin->LinkedTo.Num() != 1) continue;
			UEdGraphPin* PrevOut = InPin->LinkedTo[0];
			if (!PrevOut || IsManagedCorridorReroute(PrevOut->GetOwningNode())) continue;

			FExistingBpChain Chain;
			Chain.SrcPin = PrevOut;
			UK2Node_Knot* Cur = Head;
			TSet<UK2Node_Knot*> Visited;
			while (Cur && !Visited.Contains(Cur))
			{
				Visited.Add(Cur);
				Chain.Positions.Add(FVector2D(Cur->NodePosX, Cur->NodePosY));
				UEdGraphPin* OutPin = Cur->GetOutputPin();
				if (!OutPin || OutPin->LinkedTo.Num() != 1) { Cur = nullptr; break; }
				UEdGraphPin* NextIn = OutPin->LinkedTo[0];
				if (!NextIn) { Cur = nullptr; break; }
				if (IsManagedCorridorReroute(NextIn->GetOwningNode()))
				{
					Cur = Cast<UK2Node_Knot>(NextIn->GetOwningNode());
				}
				else
				{
					Chain.DstPin = NextIn;
					break;
				}
			}
			if (Chain.SrcPin && Chain.DstPin) ExistingChains.Add(MoveTemp(Chain));
		}

		int32 PlannedTotalDots = 0;
		for (const FCorridorRouteSpec& Spec : PlannedRoutes) PlannedTotalDots += Spec.Waypoints.Num();
		if (AllManaged.Num() == PlannedTotalDots && ExistingChains.Num() == PlannedRoutes.Num())
		{
			bool bAllMatch = true;
			for (const FCorridorRouteSpec& Spec : PlannedRoutes)
			{
				bool bFound = false;
				for (const FExistingBpChain& Chain : ExistingChains)
				{
					if (Chain.SrcPin == Spec.SrcEdPin && Chain.DstPin == Spec.DstEdPin
						&& Chain.Positions.Num() == Spec.Waypoints.Num())
					{
						bool bCoordsOk = true;
						for (int32 I = 0; I < Spec.Waypoints.Num(); ++I)
						{
							if (FMath::Abs(Chain.Positions[I].X - Spec.Waypoints[I].X) > 1.0
								|| FMath::Abs(Chain.Positions[I].Y - Spec.Waypoints[I].Y) > 1.0)
							{
								bCoordsOk = false;
								break;
							}
						}
						if (bCoordsOk) { bFound = true; break; }
					}
				}
				if (!bFound) { bAllMatch = false; break; }
			}
			if (bAllMatch) return;
		}

		if (!AllManaged.IsEmpty())
		{
			for (UK2Node_Knot* Knot : AllManaged)
			{
				Knot->Modify();
				Knot->BreakAllNodeLinks();
				Graph->RemoveNode(Knot);
				++OutRemoved;
			}
			for (const FExistingBpChain& Chain : ExistingChains)
			{
				if (Chain.SrcPin && Chain.DstPin) Chain.SrcPin->MakeLinkTo(Chain.DstPin);
			}
		}

		for (const FCorridorRouteSpec& Spec : PlannedRoutes)
		{
			if (!Spec.SrcEdPin || !Spec.DstEdPin || Spec.Waypoints.IsEmpty()) continue;
			if (!Spec.SrcEdPin->LinkedTo.Contains(Spec.DstEdPin)) continue;
			Spec.SrcEdPin->BreakLinkTo(Spec.DstEdPin);
			UEdGraphPin* PrevOut = Spec.SrcEdPin;
			for (int32 Wi = 0; Wi < Spec.Waypoints.Num(); ++Wi)
			{
				UK2Node_Knot* Knot = NewObject<UK2Node_Knot>(Graph, NAME_None, RF_Transactional);
				Knot->CreateNewGuid();
				Knot->NodeComment = CorridorRerouteCommentTag;
				Knot->NodePosX = FMath::RoundToInt(Spec.Waypoints[Wi].X);
				Knot->NodePosY = FMath::RoundToInt(Spec.Waypoints[Wi].Y);
				Graph->AddNode(Knot, false, false);
				Knot->AllocateDefaultPins();
				PrevOut->MakeLinkTo(Knot->GetInputPin());
				Knot->GetInputPin()->PinType = Spec.SrcEdPin->PinType;
				Knot->GetOutputPin()->PinType = Spec.SrcEdPin->PinType;
				Knot->NotifyPinConnectionListChanged(Knot->GetInputPin());
				PrevOut = Knot->GetOutputPin();
				++OutCreated;
			}
			PrevOut->MakeLinkTo(Spec.DstEdPin);
		}
	}

	// Persist computed node and comment positions to either a RigVM (ControlRig) model via URigVMController
	// or a standard Blueprint / AnimBlueprint UEdGraph.
	int32 ApplyGraphLayoutToAsset(
		UBlueprint* BP,
		UEdGraph* Graph,
		const TMap<FString, FIntPoint>& NodePositions,
		const TMap<FString, FCommentRectTarget>& CommentTargets,
		bool& bOutRigVMSynced,
		const TArray<FString>& CommentsToRemove = TArray<FString>(),
		const TArray<FNewCommentSpec>& CommentsToCreate = TArray<FNewCommentSpec>(),
		int32* OutCommentsCreated = nullptr,
		int32* OutCommentsRemoved = nullptr,
		bool bApplyCorridorRoutes = false,
		const TArray<FCorridorRouteSpec>& CorridorRoutes = TArray<FCorridorRouteSpec>(),
		int32* OutReroutesCreated = nullptr,
		int32* OutReroutesRemoved = nullptr)
	{
		bOutRigVMSynced = false;
		int32 Repositioned = 0;
		if (OutCommentsCreated) *OutCommentsCreated = 0;
		if (OutCommentsRemoved) *OutCommentsRemoved = 0;
		if (OutReroutesCreated) *OutReroutesCreated = 0;
		if (OutReroutesRemoved) *OutReroutesRemoved = 0;

		if (URigVMEdGraph* RigEdGraph = Cast<URigVMEdGraph>(Graph))
		{
			URigVMController* Controller = RigEdGraph->GetController();
			URigVMGraph* Model = RigEdGraph->GetModel();
			if (Controller && Model)
			{
				IRigVMEditorAssetInterface* RigAsset = Cast<IRigVMEditorAssetInterface>(BP);
				const bool bWasAutoRecompile = RigAsset ? RigAsset->GetAutoVMRecompile() : false;
				if (RigAsset && bWasAutoRecompile)
				{
					RigAsset->SetAutoVMRecompile(false);
				}
				ON_SCOPE_EXIT
				{
					if (RigAsset && bWasAutoRecompile)
					{
						RigAsset->SetAutoVMRecompile(true);
					}
				};

				Controller->OpenUndoBracket(TEXT("Monolith: arrange graph"));
				ON_SCOPE_EXIT
				{
					Controller->CloseUndoBracket();
				};

				if (!CommentsToRemove.IsEmpty())
				{
					TArray<FName> NamesToRemove;
					for (const FString& RemoveName : CommentsToRemove)
					{
						const FName FRemoveName(*RemoveName);
						if (Model->FindNodeByName(FRemoveName))
						{
							NamesToRemove.Add(FRemoveName);
						}
					}
					if (!NamesToRemove.IsEmpty() && Controller->RemoveNodesByName(NamesToRemove, true, false))
					{
						if (OutCommentsRemoved) *OutCommentsRemoved = NamesToRemove.Num();
					}
				}

				for (UEdGraphNode* Node : Graph->Nodes)
				{
					if (!Node) continue;
					if (URigVMEdGraphNode* RigNode = Cast<URigVMEdGraphNode>(Node))
					{
						const FIntPoint* Target = NodePositions.Find(Node->GetName());
						if (!Target) continue;
						const FName ModelName = RigNode->GetModelNodeName();
						if (URigVMNode* ModelNode = Model->FindNodeByName(ModelName))
						{
							const FVector2D CurPos = ModelNode->GetPosition();
							if (FMath::RoundToInt(CurPos.X) != Target->X || FMath::RoundToInt(CurPos.Y) != Target->Y)
							{
								Controller->SetNodePositionByName(ModelName, FVector2D(Target->X, Target->Y), true, false, false);
								++Repositioned;
							}
						}
					}
					else if (UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Node))
					{
						const FCommentRectTarget* Target = CommentTargets.Find(Comment->GetName());
						if (!Target) continue;
						const FName CommentName = Comment->GetFName();
						if (URigVMNode* ModelComment = Model->FindNodeByName(CommentName))
						{
							const FVector2D CurPos = ModelComment->GetPosition();
							const FVector2D CurSize = ModelComment->GetSize();
							if (FMath::RoundToInt(CurPos.X) != Target->X || FMath::RoundToInt(CurPos.Y) != Target->Y)
							{
								Controller->SetNodePositionByName(CommentName, FVector2D(Target->X, Target->Y), true, false, false);
							}
							if (FMath::RoundToInt(CurSize.X) != Target->Width || FMath::RoundToInt(CurSize.Y) != Target->Height)
							{
								Controller->SetNodeSizeByName(CommentName, FVector2D(Target->Width, Target->Height), true, false, false);
							}
							if (Target->bUpdateText)
							{
								Controller->SetCommentTextByName(CommentName, Target->Title, Target->FontSize, false, false, true, false);
							}
							if (Target->bUpdateColor)
							{
								Controller->SetNodeColorByName(CommentName, Target->Color, true, false);
							}
						}
					}
				}

				for (const FNewCommentSpec& Spec : CommentsToCreate)
				{
					if (URigVMCommentNode* Created = Controller->AddCommentNode(
						Spec.Title,
						FVector2D(Spec.X, Spec.Y),
						FVector2D(Spec.Width, Spec.Height),
						Spec.Color,
						Spec.DesiredName,
						true,
						false))
					{
						Controller->SetCommentTextByName(Created->GetFName(), Spec.Title, Spec.FontSize, false, false, true, false);
						if (OutCommentsCreated) ++(*OutCommentsCreated);
					}
				}

				if (bApplyCorridorRoutes)
				{
					int32 CreatedR = 0, RemovedR = 0;
					ApplyRigVMCorridorRoutes(Controller, Model, CorridorRoutes, CreatedR, RemovedR);
					if (OutReroutesCreated) *OutReroutesCreated = CreatedR;
					if (OutReroutesRemoved) *OutReroutesRemoved = RemovedR;
				}

				bOutRigVMSynced = true;
				return Repositioned;
			}
		}

		// Standard Blueprint / Animation Blueprint UEdGraph path.
		Graph->Modify();
		if (!CommentsToRemove.IsEmpty())
		{
			TSet<FString> RemoveSet(CommentsToRemove);
			TArray<UEdGraphNode*> ToDelete;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Node))
				{
					if (RemoveSet.Contains(Comment->GetName()))
					{
						ToDelete.Add(Comment);
					}
				}
			}
			for (UEdGraphNode* Dead : ToDelete)
			{
				Graph->RemoveNode(Dead);
				if (OutCommentsRemoved) ++(*OutCommentsRemoved);
			}
		}
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (!Node) continue;
			if (const FIntPoint* Target = NodePositions.Find(Node->GetName()))
			{
				if (Node->NodePosX != Target->X || Node->NodePosY != Target->Y)
				{
					Node->Modify();
					Node->NodePosX = Target->X;
					Node->NodePosY = Target->Y;
					++Repositioned;
				}
			}
		}
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Node);
			if (!Comment) continue;
			if (const FCommentRectTarget* Target = CommentTargets.Find(Comment->GetName()))
			{
				Comment->Modify();
				Comment->NodePosX = Target->X;
				Comment->NodePosY = Target->Y;
				Comment->NodeWidth = Target->Width;
				Comment->NodeHeight = Target->Height;
				if (Target->bUpdateText)
				{
					Comment->NodeComment = Target->Title;
					Comment->FontSize = Target->FontSize;
					Comment->bCommentBubbleVisible = false;
					Comment->bColorCommentBubble = false;
				}
				if (Target->bUpdateColor)
				{
					Comment->CommentColor = Target->Color;
				}
			}
		}
		for (const FNewCommentSpec& Spec : CommentsToCreate)
		{
			UEdGraphNode_Comment* NewComment = NewObject<UEdGraphNode_Comment>(Graph, NAME_None, RF_Transactional);
			NewComment->CreateNewGuid();
			NewComment->NodeComment = Spec.Title;
			NewComment->CommentColor = Spec.Color;
			NewComment->FontSize = Spec.FontSize;
			NewComment->bCommentBubbleVisible = false;
			NewComment->bColorCommentBubble = false;
			NewComment->NodePosX = Spec.X;
			NewComment->NodePosY = Spec.Y;
			NewComment->NodeWidth = Spec.Width;
			NewComment->NodeHeight = Spec.Height;
			Graph->AddNode(NewComment, false, false);
			if (OutCommentsCreated) ++(*OutCommentsCreated);
		}
		if (bApplyCorridorRoutes)
		{
			int32 CreatedR = 0, RemovedR = 0;
			ApplyBlueprintCorridorRoutes(Graph, CorridorRoutes, CreatedR, RemovedR);
			if (OutReroutesCreated) *OutReroutesCreated = CreatedR;
			if (OutReroutesRemoved) *OutReroutesRemoved = RemovedR;
		}
		Graph->NotifyGraphChanged();
		return Repositioned;
	}

	int32 EstimateCommentHeaderHeight(const FString& CommentText, int32 FontSize = 18)
	{
		int32 Lines = 1;
		for (TCHAR Ch : CommentText)
		{
			if (Ch == TEXT('\n')) ++Lines;
		}
		const int32 LineHeight = FMath::Max(20, FMath::CeilToInt(FontSize * 1.45f));
		return FMath::Max(72, 36 + LineHeight * Lines);
	}

	bool IsStateMachineContainer(const UEdGraph* Graph)
	{
		for (const UClass* Class=Graph->GetClass(); Class; Class=Class->GetSuperClass())
			if (Class->GetFName()==FName(TEXT("AnimationStateMachineGraph"))) return true;
		return false;
	}

	FMonolithActionResult HandleLayoutBatch(UBlueprint* BP, const TArray<UEdGraph*>& Graphs,
		const TSharedPtr<FJsonObject>& Params, bool DryRun, bool AllGraphs, int32 Jobs, bool PreserveMachines)
	{
		if (!IsInGameThread()) return FMonolithActionResult::Error(TEXT("Graph snapshots and the single layout writer require the game thread."));
		const double SnapshotStart=FPlatformTime::Seconds();
		FLayoutBatchCapture Capture;
		TArray<TSharedPtr<FJsonValue>> Reports;
		TMap<FString,int32> ReportIndices;
		{
			TGuardValue<FLayoutBatchCapture*> Scope(GLayoutBatchCapture,&Capture);
			for (UEdGraph* Graph : Graphs)
			{
				auto Child=MakeShared<FJsonObject>();Child->Values=Params->Values;
				Child->RemoveField(TEXT("graph_paths"));Child->RemoveField(TEXT("graph_name"));
				Child->SetBoolField(TEXT("all_graphs"),false);Child->SetBoolField(TEXT("dry_run"),true);
				Child->SetStringField(TEXT("formatter"),TEXT("monolith"));Child->SetStringField(TEXT("graph_path"),Graph->GetPathName());
				auto Reply=FMonolithBlueprintLayoutActions::HandleAutoLayout(Child);
				if (!Reply.bSuccess)
				{
					if (!Capture.GraphPaths.IsEmpty() && Capture.GraphPaths.Last()==Graph->GetPathName()) {Capture.GraphPaths.Pop();Capture.Inputs.pop_back();}
					Reply.Result=MakeShared<FJsonObject>();Reply.Result->SetStringField(TEXT("graph_path"),Graph->GetPathName());
					Reply.Result->SetStringField(TEXT("error"),Reply.ErrorMessage);Reply.Result->SetStringField(TEXT("disposition"),TEXT("error"));
					Reply.Result->SetNumberField(TEXT("total_nodes"),Graph->Nodes.Num());Reply.Result->SetNumberField(TEXT("nodes_repositioned"),0);
					Reply.Result->SetArrayField(TEXT("positions"),{});Reply.Result->SetArrayField(TEXT("node_sizes"),{});
				}
				ReportIndices.Add(Graph->GetPathName(),Reports.Num());
				Reports.Add(MakeShared<FJsonValueObject>(Reply.Result));
			}
		}
		const double SnapshotSeconds=FPlatformTime::Seconds()-SnapshotStart;
		auto Inputs=std::move(Capture.Inputs);
		std::vector<MonolithDataflowLayout::Result> Results(Inputs.size());
		std::vector<int> WrappedRows(Inputs.size(), 1);
		std::vector<int> WrappedRegions(Inputs.size(), 1);
		std::vector<bool> DidWrap(Inputs.size(), false);
		std::vector<double> Durations(Inputs.size(),0);
		std::vector<int> WorkerIndices(Inputs.size(),0);
		std::atomic<size_t> Next{0};std::atomic<int> Active{0},Peak{0};
		const int32 WorkerCount=FMath::Min(Jobs,static_cast<int32>(Inputs.size()));
		const double ComputeStart=FPlatformTime::Seconds();
		TArray<TFuture<void>> Workers;
		for (int32 Worker=0;Worker<WorkerCount;++Worker)
		{
			Workers.Add(Async(EAsyncExecution::ThreadPool,[&Inputs,&Results,&WrappedRows,&WrappedRegions,&DidWrap,&Durations,&WorkerIndices,&Next,&Active,&Peak,Worker]()
			{
				for (;;)
				{
					const size_t I=Next.fetch_add(1);if (I>=Inputs.size()) break;
					const int Running=Active.fetch_add(1)+1;int Previous=Peak.load();
					while (Running>Previous && !Peak.compare_exchange_weak(Previous,Running)) {}
					const auto Start=std::chrono::steady_clock::now();
					if (Inputs[I].bUseWrapped)
					{
						const auto WR=MonolithDataflowLayout::ArrangeWrapped(Inputs[I].Nodes,Inputs[I].Edges,Inputs[I].ExplicitRegions,Inputs[I].WrapCfg);
						Results[I].Positions=WR.Positions;
						Results[I].Layers=WR.Layers;
						WrappedRows[I]=WR.RowCount;
						WrappedRegions[I]=static_cast<int>(WR.Regions.size());
						DidWrap[I]=WR.bWrapped;
					}
					else
					{
						Results[I]=MonolithDataflowLayout::Arrange(Inputs[I].Nodes,Inputs[I].Edges,Inputs[I].Horizontal,Inputs[I].Vertical);
					}
					Durations[I]=std::chrono::duration<double>(std::chrono::steady_clock::now()-Start).count();
					WorkerIndices[I]=Worker;Active.fetch_sub(1);
				}
			}));
		}
		for (auto& Worker : Workers) Worker.Wait();
		const double ComputeSeconds=FPlatformTime::Seconds()-ComputeStart;
		double TotalCompute=0;
		for (int32 I=0;I<Capture.GraphPaths.Num();++I)
		{
			auto Report=Reports[ReportIndices[Capture.GraphPaths[I]]]->AsObject();
			const auto& Original=Report->GetArrayField(TEXT("node_sizes"));
			const auto& PriorPositions=Report->GetArrayField(TEXT("positions"));
			if (Results[I].Positions.size()!=static_cast<size_t>(Original.Num()))
				return FMonolithActionResult::Error(TEXT("Incomplete pure layout result; no graph was changed."));
			TArray<TSharedPtr<FJsonValue>> Positions;int32 Moves=0,MaxLayer=0;
			const int32 BaseY = Inputs[I].TopYOffset;
			for (int32 N=0;N<Original.Num();++N)
			{
				auto P=MakeShared<FJsonObject>();P->Values=PriorPositions[N]->AsObject()->Values;
				const int32 X=FMath::RoundToInt(Results[I].Positions[N].X)+50,Y=FMath::RoundToInt(Results[I].Positions[N].Y)+BaseY;
				P->SetNumberField(TEXT("x"),X);P->SetNumberField(TEXT("y"),Y);Positions.Add(MakeShared<FJsonValueObject>(P));
				if (X!=Original[N]->AsObject()->GetIntegerField(TEXT("original_x")) || Y!=Original[N]->AsObject()->GetIntegerField(TEXT("original_y"))) ++Moves;
				MaxLayer=FMath::Max(MaxLayer,Results[I].Layers[N]);
			}
			Report->SetArrayField(TEXT("positions"),Positions);Report->SetNumberField(TEXT("nodes_repositioned"),Moves);
			Report->SetNumberField(TEXT("layers"),MaxLayer+1);Report->RemoveField(TEXT("layer_info"));
			Report->SetBoolField(TEXT("wrapped"),DidWrap[I]);
			Report->SetNumberField(TEXT("wrapped_rows"),WrappedRows[I]);
			Report->SetNumberField(TEXT("wrapped_regions"),WrappedRegions[I]);
			Report->SetNumberField(TEXT("compute_seconds"),Durations[I]);Report->SetNumberField(TEXT("compute_worker"),WorkerIndices[I]);
			TotalCompute+=Durations[I];
		}
		int32 TotalMoves=0,Preserved=0,Empty=0,Errors=0;
		for (int32 G=0;G<Graphs.Num();++G)
		{
			auto Report=Reports[G]->AsObject();
			if (Report->HasField(TEXT("error"))) {++Errors;continue;}
			const int32 Nodes=Report->GetIntegerField(TEXT("total_nodes"));
			const bool KeepMachine=PreserveMachines && IsStateMachineContainer(Graphs[G]);
			if (!Nodes) {Report->SetStringField(TEXT("disposition"),TEXT("empty"));++Empty;}
			else if (KeepMachine || Nodes==1)
			{
				const auto& Sizes=Report->GetArrayField(TEXT("node_sizes"));const auto& Positions=Report->GetArrayField(TEXT("positions"));
				for (int32 N=0;N<Sizes.Num();++N)
				{
					Positions[N]->AsObject()->SetNumberField(TEXT("x"),Sizes[N]->AsObject()->GetNumberField(TEXT("original_x")));
					Positions[N]->AsObject()->SetNumberField(TEXT("y"),Sizes[N]->AsObject()->GetNumberField(TEXT("original_y")));
				}
				Report->SetNumberField(TEXT("nodes_repositioned"),0);
				Report->SetStringField(TEXT("disposition"),KeepMachine?TEXT("preserved_state_machine"):TEXT("single_node"));
				if (KeepMachine) {Report->RemoveField(TEXT("overlap_count"));Report->SetStringField(TEXT("geometry_policy"),TEXT("preserved_coordinates_not_reflowed"));}
				if (KeepMachine) ++Preserved;
			}
			else Report->SetStringField(TEXT("disposition"),Report->GetIntegerField(TEXT("nodes_repositioned"))?TEXT("arranged"):TEXT("unchanged"));
			Report->SetBoolField(TEXT("dry_run"),DryRun);
			if (!Report->HasField(TEXT("layout_strategy"))) Report->SetStringField(TEXT("layout_strategy"),TEXT("sugiyama"));
			// Check every computed rectangle before the single writer begins.
			const auto& Positions=Report->GetArrayField(TEXT("positions"));const auto& Sizes=Report->GetArrayField(TEXT("node_sizes"));
			if (!KeepMachine) for (int32 A=0;A<Positions.Num();++A) for (int32 B=A+1;B<Positions.Num();++B)
			{
				auto PA=Positions[A]->AsObject(),PB=Positions[B]->AsObject(),SA=Sizes[A]->AsObject(),SB=Sizes[B]->AsObject();
				if (PA->GetNumberField(TEXT("x"))<PB->GetNumberField(TEXT("x"))+SB->GetNumberField(TEXT("width")) && PB->GetNumberField(TEXT("x"))<PA->GetNumberField(TEXT("x"))+SA->GetNumberField(TEXT("width")) &&
					PA->GetNumberField(TEXT("y"))<PB->GetNumberField(TEXT("y"))+SB->GetNumberField(TEXT("height")) && PB->GetNumberField(TEXT("y"))<PA->GetNumberField(TEXT("y"))+SA->GetNumberField(TEXT("height")))
					{Report->SetStringField(TEXT("error"),TEXT("Overlapping batch candidate; no graph was changed."));Report->SetStringField(TEXT("disposition"),TEXT("error"));}
			}
			if (Report->HasField(TEXT("error"))) ++Errors;
			TotalMoves+=Report->GetIntegerField(TEXT("nodes_repositioned"));
		}
		const double ApplyStart=FPlatformTime::Seconds();
		bool bAnyRigVMSynced = false;
		if (!DryRun && TotalMoves && !Errors)
		{
			FScopedTransaction Transaction(NSLOCTEXT("Monolith","BatchLayout","Monolith: apply computed graph layouts"));BP->Modify();
			for (int32 G=0;G<Graphs.Num();++G)
			{
				auto Report=Reports[G]->AsObject();if (!Report->GetIntegerField(TEXT("nodes_repositioned"))) continue;
				UEdGraph* Graph=Graphs[G];
				TMap<FString,FIntPoint> NodePosMap;
				TMap<FString,TSharedPtr<FJsonObject>> Positions,Sizes;
				for (const auto& Value : Report->GetArrayField(TEXT("positions")))
				{
					auto Obj = Value->AsObject();
					const FString Name = Obj->GetStringField(TEXT("node_name"));
					Positions.Add(Name, Obj);
					NodePosMap.Add(Name, FIntPoint(Obj->GetIntegerField(TEXT("x")), Obj->GetIntegerField(TEXT("y"))));
				}
				for (const auto& Value : Report->GetArrayField(TEXT("node_sizes"))) Sizes.Add(Value->AsObject()->GetStringField(TEXT("node_id")),Value->AsObject());
				TMap<FString,FCommentRectTarget> CommentTargets;
				for (UEdGraphNode* Node : Graph->Nodes)
				{
					if (!Node) continue;
					UEdGraphNode_Comment* Comment=Cast<UEdGraphNode_Comment>(Node);if (!Comment) continue;
					int32 MinX=MAX_int32,MinY=MAX_int32,MaxX=MIN_int32,MaxY=MIN_int32;
					for (const auto& Pair : Sizes)
					{
						auto Size=Pair.Value;const int32 OX=Size->GetIntegerField(TEXT("original_x")),OY=Size->GetIntegerField(TEXT("original_y"));
						if (OX<Comment->NodePosX || OX>Comment->NodePosX+Comment->NodeWidth || OY<Comment->NodePosY || OY>Comment->NodePosY+Comment->NodeHeight) continue;
						auto P=Positions[Pair.Key];const int32 X=P->GetIntegerField(TEXT("x")),Y=P->GetIntegerField(TEXT("y"));
						MinX=FMath::Min(MinX,X);MinY=FMath::Min(MinY,Y);MaxX=FMath::Max(MaxX,X+Size->GetIntegerField(TEXT("width")));MaxY=FMath::Max(MaxY,Y+Size->GetIntegerField(TEXT("height")));
					}
					if (MinX!=MAX_int32)
					{
						const int32 Pad = 44;
						const int32 Header = EstimateCommentHeaderHeight(Comment->NodeComment);
						CommentTargets.Add(Comment->GetName(), {MinX - Pad, MinY - Header, MaxX - MinX + Pad * 2, MaxY - MinY + Header + Pad});
					}
				}
				bool bGraphRigVMSynced = false;
				ApplyGraphLayoutToAsset(BP, Graph, NodePosMap, CommentTargets, bGraphRigVMSynced);
				Report->SetBoolField(TEXT("rigvm_synced"), bGraphRigVMSynced);
				if (bGraphRigVMSynced) bAnyRigVMSynced = true;
			}
			if (!bAnyRigVMSynced)
			{
				FBlueprintEditorUtils::MarkBlueprintAsModified(BP);
			}
		}
		auto Result=MakeShared<FJsonObject>();Result->SetArrayField(TEXT("graphs"),Reports);
		TArray<TSharedPtr<FJsonValue>> Paths;for (UEdGraph* Graph : Graphs) Paths.Add(MakeShared<FJsonValueString>(Graph->GetPathName()));
		Result->SetArrayField(TEXT("graph_paths"),Paths);Result->SetStringField(TEXT("mode"),AllGraphs?TEXT("all_live_graphs"):TEXT("scoped_graphs"));
		Result->SetBoolField(TEXT("dry_run"),DryRun);Result->SetNumberField(TEXT("graph_count"),Graphs.Num());
		Result->SetBoolField(TEXT("success"),Errors==0);Result->SetNumberField(TEXT("failed_graph_count"),Errors);
		Result->SetBoolField(TEXT("write_performed"),!DryRun && TotalMoves>0 && Errors==0);
		Result->SetNumberField(TEXT("jobs_requested"),Jobs);Result->SetNumberField(TEXT("workers_used"),WorkerCount);Result->SetNumberField(TEXT("peak_compute_concurrency"),Peak.load());
		Result->SetNumberField(TEXT("compute_seconds_total"),TotalCompute);Result->SetNumberField(TEXT("compute_wall_seconds"),ComputeSeconds);Result->SetNumberField(TEXT("snapshot_seconds"),SnapshotSeconds);
		Result->SetNumberField(TEXT("apply_seconds"),FPlatformTime::Seconds()-ApplyStart);Result->SetNumberField(TEXT("nodes_repositioned"),TotalMoves);
		Result->SetStringField(TEXT("write_owner"),TEXT("game_thread"));Result->SetNumberField(TEXT("preserved_state_machine_count"),Preserved);Result->SetNumberField(TEXT("empty_graph_count"),Empty);
		return FMonolithActionResult::Success(Result);
	}

	// --- Node classification ---
	enum class ELayoutNodeKind : uint8
	{
		Entry,      // Event / FunctionEntry — no incoming exec, starts a chain
		ExecChain,  // Has exec pins on both sides (or only input exec)
		DataOnly,   // No exec pins at all (pure math, getters, etc.)
		Comment,    // EdGraphNode_Comment — skip layout, resize after
		Reroute,    // UK2Node_Knot
	};

	// --- Edge classification ---
	struct FLayoutEdge
	{
		int32 FromNode;
		int32 ToNode;
		int32 Weight;   // 5 for exec, 1 for data
		bool bReversed; // True if this was a back-edge (cycle breaking)
		const UEdGraphPin* FromPin = nullptr;
		const UEdGraphPin* ToPin = nullptr;
	};

	// --- Per-node layout data ---
	struct FLayoutNode
	{
		UEdGraphNode* GraphNode = nullptr;
		int32 Index = -1;
		ELayoutNodeKind Kind = ELayoutNodeKind::DataOnly;
		int32 Layer = -1;           // Assigned during layering
		int32 OrderInLayer = -1;    // Position within layer (crossing minimization)
		float Barycenter = 0.f;
		bool bPinned = false;       // If true, don't move this node

		// Estimated dimensions
		float EstWidth = 300.f;
		float EstHeight = 74.f;

		// Original position (saved before layout for comment containment checks)
		int32 OrigX = 0;
		int32 OrigY = 0;

		// Final position
		int32 FinalX = 0;
		int32 FinalY = 0;

		// Adjacency (indices into the edge array)
		TArray<int32> OutEdges;
		TArray<int32> InEdges;
	};

	// --- Helpers ---

	bool IsExecPin(const UEdGraphPin* Pin)
	{
		if (!Pin) return false;
		if (Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec) return true;
		if (const UScriptStruct* Struct = Cast<UScriptStruct>(Pin->PinType.PinSubCategoryObject.Get()))
		{
			return Struct->IsChildOf(FRigVMExecutePin::StaticStruct());
		}
		return false;
	}

	bool HasExecPins(UEdGraphNode* Node)
	{
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin && !Pin->bHidden && IsExecPin(Pin))
			{
				return true;
			}
		}
		return false;
	}

	bool HasIncomingExec(UEdGraphNode* Node)
	{
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin && !Pin->bHidden && IsExecPin(Pin) && Pin->Direction == EGPD_Input)
			{
				// Check if anything is actually connected
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
				{
					if (Linked && Linked->GetOwningNode()) return true;
				}
			}
		}
		return false;
	}

	bool HasOutgoingExec(UEdGraphNode* Node)
	{
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin && !Pin->bHidden && IsExecPin(Pin) && Pin->Direction == EGPD_Output)
			{
				return true;
			}
		}
		return false;
	}

	ELayoutNodeKind ClassifyNode(UEdGraphNode* Node)
	{
		if (Cast<UEdGraphNode_Comment>(Node))
		{
			return ELayoutNodeKind::Comment;
		}
		if (Cast<UK2Node_Knot>(Node))
		{
			return ELayoutNodeKind::Reroute;
		}

		bool bHasExec = HasExecPins(Node);
		if (!bHasExec)
		{
			return ELayoutNodeKind::DataOnly;
		}

		// Entry nodes: have outgoing exec but no incoming exec connections
		// Events, FunctionEntry, CustomEvent all qualify
		if (Cast<UK2Node_Event>(Node) || Cast<UK2Node_CustomEvent>(Node) || Cast<UK2Node_FunctionEntry>(Node))
		{
			return ELayoutNodeKind::Entry;
		}

		// Also classify as entry if it has exec outputs but no connected incoming exec
		if (HasOutgoingExec(Node) && !HasIncomingExec(Node))
		{
			return ELayoutNodeKind::Entry;
		}

		return ELayoutNodeKind::ExecChain;
	}

	// The estimate itself lives in MonolithBlueprintNodeGeometry so that
	// add_node's default placement and this file's overlap test cannot disagree
	// about what a node occupies (issue #132).
	void EstimateNodeSize(FLayoutNode& LN)
	{
		MonolithBlueprintNodeGeometry::EstimateNodeSize(LN.GraphNode, LN.EstWidth, LN.EstHeight);
	}

	void MeasureDescendantWidgets(const TSharedRef<SWidget>& Widget, const FGeometry& Geometry,
		const TSet<TSharedRef<SWidget>>& Targets, TMap<TSharedRef<SWidget>, FArrangedWidget>& Found)
	{
		if (Found.Num() == Targets.Num()) return;
		if (Targets.Contains(Widget)) Found.Add(Widget, FArrangedWidget(Widget, Geometry));
		FArrangedChildren Children(EVisibility::Visible);
		Widget->ArrangeChildren(Geometry, Children);
		for (int32 I=0; I<Children.Num(); ++I)
			MeasureDescendantWidgets(Children[I].Widget, Children[I].Geometry, Targets, Found);
	}

	/** The node's footprint at the position it held when layout started. */
	MonolithBlueprintNodeGeometry::FNodeRect OriginalRect(const FLayoutNode& LN)
	{
		MonolithBlueprintNodeGeometry::FNodeRect Rect;
		Rect.X = (float)LN.OrigX;
		Rect.Y = (float)LN.OrigY;
		Rect.Width = LN.EstWidth;
		Rect.Height = LN.EstHeight;
		// The former inline estimate used the same formula now centralized in
		// MonolithBlueprintNodeGeometry::EstimateNodeSize; keeping one source of
		// truth prevents add_node and auto_layout from disagreeing on pile tests.
		return Rect;
	}

	// Count crossings between two adjacent layers
	int32 CountCrossings(
		const TArray<int32>& LayerA,
		const TArray<int32>& LayerB,
		const TArray<FLayoutNode>& Nodes,
		const TArray<FLayoutEdge>& Edges)
	{
		// Build edge list between the two layers as (posA, posB) pairs
		TArray<TPair<int32, int32>> EdgePositions;

		// Map node index -> position in its layer
		TMap<int32, int32> PosInLayer;
		for (int32 i = 0; i < LayerA.Num(); i++) PosInLayer.Add(LayerA[i], i);
		for (int32 i = 0; i < LayerB.Num(); i++) PosInLayer.Add(LayerB[i], i);

		for (int32 AIdx : LayerA)
		{
			const FLayoutNode& AN = Nodes[AIdx];
			for (int32 EI : AN.OutEdges)
			{
				const FLayoutEdge& E = Edges[EI];
				int32 TargetIdx = E.bReversed ? E.FromNode : E.ToNode;
				if (PosInLayer.Contains(TargetIdx))
				{
					// Check target is in LayerB
					bool bInLayerB = false;
					for (int32 BI : LayerB)
					{
						if (BI == TargetIdx) { bInLayerB = true; break; }
					}
					if (bInLayerB)
					{
						EdgePositions.Add(TPair<int32, int32>(PosInLayer[AIdx], PosInLayer[TargetIdx]));
					}
				}
			}
		}

		// Count inversions (crossings)
		int32 Crossings = 0;
		for (int32 i = 0; i < EdgePositions.Num(); i++)
		{
			for (int32 j = i + 1; j < EdgePositions.Num(); j++)
			{
				if ((EdgePositions[i].Key < EdgePositions[j].Key && EdgePositions[i].Value > EdgePositions[j].Value) ||
					(EdgePositions[i].Key > EdgePositions[j].Key && EdgePositions[i].Value < EdgePositions[j].Value))
				{
					Crossings++;
				}
			}
		}
		return Crossings;
	}

} // anonymous namespace

// ============================================================================
//  Main auto_layout handler
// ============================================================================

FMonolithActionResult FMonolithBlueprintLayoutActions::HandleAutoLayout(const TSharedPtr<FJsonObject>& Params)
{
	// --- Parse params ---
	FString AssetPath;
	UBlueprint* BP = MonolithBlueprintInternal::LoadBlueprintFromParams(Params, AssetPath);
	if (!BP)
	{
		return FMonolithActionResult::Error(FString::Printf(TEXT("Blueprint not found: %s"), *AssetPath));
	}

	FString GraphName;
	Params->TryGetStringField(TEXT("graph_name"), GraphName);
	if (GraphName.IsEmpty()) GraphName = TEXT("EventGraph");

	int32 HSpacing = Params->HasField(TEXT("horizontal_spacing"))
		? static_cast<int32>(Params->GetNumberField(TEXT("horizontal_spacing"))) : 350;
	int32 VSpacing = Params->HasField(TEXT("vertical_spacing"))
		? static_cast<int32>(Params->GetNumberField(TEXT("vertical_spacing"))) : 80;

	FString LayoutMode;
	Params->TryGetStringField(TEXT("layout_mode"), LayoutMode);
	if (LayoutMode.IsEmpty()) LayoutMode = TEXT("all");

	FString Formatter;
	Params->TryGetStringField(TEXT("formatter"), Formatter);
	if (Formatter.IsEmpty()) Formatter = TEXT("auto");

	// Validate formatter
	if (Formatter != TEXT("auto") && Formatter != TEXT("blueprint_assist") && Formatter != TEXT("monolith"))
	{
		return FMonolithActionResult::Error(FString::Printf(
			TEXT("Unknown formatter '%s'. Valid: 'auto', 'blueprint_assist', 'monolith'"), *Formatter));
	}

	// Validate layout_mode
	if (LayoutMode != TEXT("all") && LayoutMode != TEXT("new_only") && LayoutMode != TEXT("selected"))
	{
		return FMonolithActionResult::Error(FString::Printf(
			TEXT("Invalid layout_mode '%s'. Must be 'all', 'new_only', or 'selected'."), *LayoutMode));
	}

	// Parse node_ids for "selected" mode
	TSet<FString> SelectedNodeIds;
	if (LayoutMode == TEXT("selected"))
	{
		const TArray<TSharedPtr<FJsonValue>>* NodeIdsArr = nullptr;
		if (Params->TryGetArrayField(TEXT("node_ids"), NodeIdsArr) && NodeIdsArr)
		{
			for (const auto& V : *NodeIdsArr)
			{
				FString Id = V->AsString();
				if (!Id.IsEmpty()) SelectedNodeIds.Add(Id);
			}
		}
		if (SelectedNodeIds.Num() == 0)
		{
			return FMonolithActionResult::Error(TEXT("layout_mode='selected' requires a non-empty 'node_ids' array."));
		}
	}


	bool bDryRun = false;
	Params->TryGetBoolField(TEXT("dry_run"), bDryRun);
	FString SizeSource = TEXT("estimated");
	Params->TryGetStringField(TEXT("size_source"), SizeSource);
	if (SizeSource != TEXT("estimated") && SizeSource != TEXT("widget"))
		return FMonolithActionResult::Error(TEXT("size_source must be estimated or widget."));
	if (SizeSource == TEXT("widget"))
	{
		if (!FSlateApplication::IsInitialized() || IsRunningCommandlet())
			return FMonolithActionResult::Error(TEXT("Widget measurement requires an interactive Slate editor; no coordinates changed."));
		if (Formatter == TEXT("blueprint_assist"))
			return FMonolithActionResult::Error(TEXT("Widget measurement requires formatter=monolith."));
		Formatter = TEXT("monolith");
	}
	bool bAllGraphs = false;
	Params->TryGetBoolField(TEXT("all_graphs"), bAllGraphs);
	const int32 Jobs=Params->HasField(TEXT("jobs"))?static_cast<int32>(Params->GetNumberField(TEXT("jobs"))):4;
	if (Jobs<1 || Jobs>16) return FMonolithActionResult::Error(TEXT("jobs must be between 1 and 16."));
	bool PreserveMachines=false;Params->TryGetBoolField(TEXT("preserve_state_machines"),PreserveMachines);
	FString StateMachineLayout=TEXT("legacy");Params->TryGetStringField(TEXT("state_machine_layout"),StateMachineLayout);
	if (StateMachineLayout!=TEXT("legacy") && StateMachineLayout!=TEXT("native_avoidance"))
		return FMonolithActionResult::Error(TEXT("state_machine_layout must be legacy or native_avoidance."));
	if (Params->HasField(TEXT("state_positions")) && StateMachineLayout!=TEXT("native_avoidance"))
		return FMonolithActionResult::Error(TEXT("state_positions requires state_machine_layout=native_avoidance."));
	if (StateMachineLayout==TEXT("native_avoidance") && (bAllGraphs || Params->HasField(TEXT("graph_paths")) || PreserveMachines || LayoutMode!=TEXT("all") || Formatter==TEXT("blueprint_assist")))
		return FMonolithActionResult::Error(TEXT("native_avoidance requires one exact graph, layout_mode=all and preserve_state_machines=false; graph batches and Blueprint Assist are unsupported."));
	const bool HasGraphPaths=Params->HasField(TEXT("graph_paths"));
	if (HSpacing < 32 || VSpacing < 16)
		return FMonolithActionResult::Error(TEXT("Spacing must be at least 32 horizontal and 16 vertical."));
	const double MaxWidth = Params->HasField(TEXT("max_width")) ? Params->GetNumberField(TEXT("max_width")) : 0.0;
	if (MaxWidth < 0.0 || (MaxWidth > 0.0 && MaxWidth < 400.0))
		return FMonolithActionResult::Error(TEXT("max_width must be 0 (disabled) or at least 400 pixels."));
	FString WrapMode = TEXT("auto");
	Params->TryGetStringField(TEXT("wrap_mode"), WrapMode);
	if (WrapMode.IsEmpty()) WrapMode = TEXT("auto");
	if (WrapMode != TEXT("auto") && WrapMode != TEXT("comments") && WrapMode != TEXT("chunks") && WrapMode != TEXT("none"))
		return FMonolithActionResult::Error(TEXT("wrap_mode must be 'auto', 'comments', 'chunks', or 'none'."));
	const int32 RowSpacing = Params->HasField(TEXT("row_spacing")) ? static_cast<int32>(Params->GetNumberField(TEXT("row_spacing"))) : 120;
	const int32 RegionSpacing = Params->HasField(TEXT("region_spacing")) ? static_cast<int32>(Params->GetNumberField(TEXT("region_spacing"))) : 120;
	if (RowSpacing < 32 || RegionSpacing < 32)
		return FMonolithActionResult::Error(TEXT("row_spacing and region_spacing must be at least 32 pixels."));

	// Parse optional explicit semantic regions, top banner, and comment replacement flag.
	TArray<FExplicitRegionSpec> ParsedRegions;
	if (Params->HasField(TEXT("regions")))
	{
		const TArray<TSharedPtr<FJsonValue>>* RegionsArr = nullptr;
		if (!Params->TryGetArrayField(TEXT("regions"), RegionsArr) || !RegionsArr || RegionsArr->IsEmpty())
			return FMonolithActionResult::Error(TEXT("regions must be a non-empty array of region objects."));
		for (int32 RIdx = 0; RIdx < RegionsArr->Num(); ++RIdx)
		{
			const TSharedPtr<FJsonObject>* RObj = nullptr;
			if (!(*RegionsArr)[RIdx].IsValid() || !(*RegionsArr)[RIdx]->TryGetObject(RObj) || !RObj || !(*RObj).IsValid())
				return FMonolithActionResult::Error(FString::Printf(TEXT("regions[%d] must be a JSON object."), RIdx));
			FExplicitRegionSpec Spec;
			(*RObj)->TryGetStringField(TEXT("title"), Spec.Title);
			(*RObj)->TryGetStringField(TEXT("comment_node"), Spec.CommentNodeName);
			if ((*RObj)->HasField(TEXT("font_size")))
			{
				Spec.FontSize = FMath::Clamp(static_cast<int32>((*RObj)->GetNumberField(TEXT("font_size"))), 10, 48);
			}
			if ((*RObj)->HasField(TEXT("color")))
			{
				const TArray<TSharedPtr<FJsonValue>>* ColorArr = nullptr;
				if (!(*RObj)->TryGetArrayField(TEXT("color"), ColorArr) || !ColorArr || !ParseLinearColorArray(*ColorArr, Spec.Color))
					return FMonolithActionResult::Error(FString::Printf(TEXT("regions[%d].color must be an array of 3 or 4 numbers in [0, 1]."), RIdx));
				Spec.bHasColor = true;
			}
			else
			{
				Spec.Color = GetDefaultRegionColor(RIdx);
			}
			const TArray<TSharedPtr<FJsonValue>>* NodesArr = nullptr;
			if (!(*RObj)->TryGetArrayField(TEXT("nodes"), NodesArr) || !NodesArr || NodesArr->IsEmpty())
				return FMonolithActionResult::Error(FString::Printf(TEXT("regions[%d].nodes must be a non-empty array of node IDs."), RIdx));
			for (const TSharedPtr<FJsonValue>& NV : *NodesArr)
			{
				FString Key;
				if (!NV.IsValid() || !NV->TryGetString(Key) || Key.IsEmpty())
					return FMonolithActionResult::Error(FString::Printf(TEXT("regions[%d].nodes must contain non-empty strings."), RIdx));
				Spec.NodeKeys.Add(Key);
			}
			ParsedRegions.Add(MoveTemp(Spec));
		}
	}

	FBannerSpec BannerSpec;
	if (Params->HasField(TEXT("banner")))
	{
		FString BannerStr;
		const TSharedPtr<FJsonObject>* BannerObj = nullptr;
		if (Params->TryGetStringField(TEXT("banner"), BannerStr))
		{
			if (BannerStr.IsEmpty())
				return FMonolithActionResult::Error(TEXT("banner string must be non-empty."));
			BannerSpec.bPresent = true;
			BannerSpec.Title = BannerStr;
		}
		else if (Params->TryGetObjectField(TEXT("banner"), BannerObj) && BannerObj && (*BannerObj).IsValid())
		{
			(*BannerObj)->TryGetStringField(TEXT("title"), BannerSpec.Title);
			(*BannerObj)->TryGetStringField(TEXT("comment_node"), BannerSpec.CommentNodeName);
			if (BannerSpec.Title.IsEmpty() && BannerSpec.CommentNodeName.IsEmpty())
				return FMonolithActionResult::Error(TEXT("banner object must specify a non-empty title or comment_node."));
			if ((*BannerObj)->HasField(TEXT("font_size")))
			{
				BannerSpec.FontSize = FMath::Clamp(static_cast<int32>((*BannerObj)->GetNumberField(TEXT("font_size"))), 10, 48);
			}
			if ((*BannerObj)->HasField(TEXT("color")))
			{
				const TArray<TSharedPtr<FJsonValue>>* ColorArr = nullptr;
				if (!(*BannerObj)->TryGetArrayField(TEXT("color"), ColorArr) || !ColorArr || !ParseLinearColorArray(*ColorArr, BannerSpec.Color))
					return FMonolithActionResult::Error(TEXT("banner.color must be an array of 3 or 4 numbers in [0, 1]."));
				BannerSpec.bHasColor = true;
			}
			BannerSpec.bPresent = true;
		}
		else
		{
			return FMonolithActionResult::Error(TEXT("banner must be a string or an object {title, color, font_size, comment_node}."));
		}
	}

	bool bReplaceExistingComments = false;
	Params->TryGetBoolField(TEXT("replace_existing_comments"), bReplaceExistingComments);
	if (bReplaceExistingComments && ParsedRegions.IsEmpty() && !BannerSpec.bPresent)
		return FMonolithActionResult::Error(TEXT("replace_existing_comments=true requires regions or banner."));

	bool bRouteCrossRowWires = false;
	Params->TryGetBoolField(TEXT("route_cross_row_wires"), bRouteCrossRowWires);

	const bool bHasSemanticSpecs = !ParsedRegions.IsEmpty() || BannerSpec.bPresent || bRouteCrossRowWires;
	if (bHasSemanticSpecs)
	{
		if (bAllGraphs || HasGraphPaths || LayoutMode != TEXT("all") || StateMachineLayout == TEXT("native_avoidance"))
			return FMonolithActionResult::Error(TEXT("regions/banner/route_cross_row_wires require a single graph, layout_mode='all', and state_machine_layout='legacy'."));
		if (Formatter == TEXT("blueprint_assist"))
			return FMonolithActionResult::Error(TEXT("regions/banner/route_cross_row_wires require formatter='monolith'."));
		Formatter = TEXT("monolith");
	}

	if (MaxWidth > 0.0 && WrapMode != TEXT("none"))
	{
		if (Formatter == TEXT("blueprint_assist"))
			return FMonolithActionResult::Error(TEXT("max_width wrapping requires formatter=monolith."));
		Formatter = TEXT("monolith");
	}
	if (bDryRun && Formatter == TEXT("blueprint_assist"))
		return FMonolithActionResult::Error(TEXT("dry_run requires the built-in formatter."));
	if (bDryRun) Formatter = TEXT("monolith");

	TArray<UEdGraph*> Graphs;
	BP->GetAllGraphs(Graphs);
	TSet<UEdGraph*> SeenGraphs;
	Graphs.RemoveAll([&](UEdGraph* G) {
		if (!G || SeenGraphs.Contains(G)) return true;
		SeenGraphs.Add(G); return false;
	});
	Graphs.Sort([](const UEdGraph& A, const UEdGraph& B) { return A.GetPathName() < B.GetPathName(); });
	if (bAllGraphs || HasGraphPaths)
	{
		if (LayoutMode != TEXT("all") || Params->HasField(TEXT("graph_path")) || Params->HasField(TEXT("graph_name")))
			return FMonolithActionResult::Error(TEXT("Graph batches require layout_mode=all and no single-graph selector."));
		if (bAllGraphs && HasGraphPaths) return FMonolithActionResult::Error(TEXT("Choose all_graphs or graph_paths, not both."));
		if (HasGraphPaths)
		{
			const TArray<TSharedPtr<FJsonValue>>* Requested=nullptr;
			if (!Params->TryGetArrayField(TEXT("graph_paths"),Requested) || !Requested || Requested->IsEmpty())
				return FMonolithActionResult::Error(TEXT("graph_paths must be a nonempty array of exact paths."));
			TSet<FString> Paths;
			for (const auto& Value : *Requested)
			{
				const FString Path=Value->AsString();
				if (Path.IsEmpty() || Paths.Contains(Path) || !Graphs.ContainsByPredicate([&](UEdGraph* G){return G->GetPathName()==Path;}))
					return FMonolithActionResult::Error(TEXT("Every batch graph path must name one unique live graph; no graph was changed."));
				Paths.Add(Path);
			}
			Graphs.RemoveAll([&](UEdGraph* G){return !Paths.Contains(G->GetPathName());});
		}
		return HandleLayoutBatch(BP,Graphs,Params,bDryRun,bAllGraphs,Jobs,PreserveMachines);
	}
	FString GraphPath;
	Params->TryGetStringField(TEXT("graph_path"), GraphPath);
	UEdGraph* Graph = nullptr;
	for (UEdGraph* Candidate : Graphs)
	{
		if (GraphPath.IsEmpty() ? Candidate->GetName() == GraphName : Candidate->GetPathName() == GraphPath)
		{
			if (Graph) return FMonolithActionResult::Error(TEXT("Ambiguous graph name; specify graph_path."));
			Graph = Candidate;
		}
	}
	if (!Graph)
	{
		return FMonolithActionResult::Error(FString::Printf(
			TEXT("Graph '%s' not found in Blueprint '%s'."), *GraphName, *AssetPath));
	}

	// --- Formatter dispatch ---
	if (StateMachineLayout==TEXT("native_avoidance"))
		return MonolithNativeStateMachineLayout::Handle(BP,Graph,Params,bDryRun);
	if (Formatter == TEXT("auto") || Formatter == TEXT("blueprint_assist"))
	{
		bool bExplicitBA = (Formatter == TEXT("blueprint_assist"));
		bool bBAAvailable = IMonolithGraphFormatter::IsAvailable()
			&& IMonolithGraphFormatter::Get().SupportsGraph(Graph);

		if (bBAAvailable)
		{
			int32 NodesFormatted = 0;
			FString ErrorMessage;
			if (IMonolithGraphFormatter::Get().FormatGraph(Graph, NodesFormatted, ErrorMessage))
			{
				auto Result = MakeShared<FJsonObject>();
				Result->SetStringField(TEXT("formatter_used"), TEXT("blueprint_assist"));
				Result->SetNumberField(TEXT("nodes_formatted"), NodesFormatted);

				FMonolithFormatterInfo Info = IMonolithGraphFormatter::Get().GetFormatterInfo(Graph);
				Result->SetStringField(TEXT("formatter_type"), Info.FormatterType);
				Result->SetStringField(TEXT("graph_class"), Info.GraphClassName);

				// Warn if BA-incompatible params were set
				if (LayoutMode != TEXT("all") || SelectedNodeIds.Num() > 0)
				{
					Result->SetStringField(TEXT("warning"),
						TEXT("layout_mode and node_ids are ignored by Blueprint Assist formatter"));
				}

				return FMonolithActionResult::Success(Result);
			}

			if (bExplicitBA)
			{
				return FMonolithActionResult::Error(FString::Printf(
					TEXT("Blueprint Assist formatter failed: %s"), *ErrorMessage));
			}

			// "auto" mode: BA failed, fall through to built-in with warning
			UE_LOG(LogMonolith, Warning,
				TEXT("BA formatter failed (%s), falling back to built-in"), *ErrorMessage);
		}
		else if (bExplicitBA)
		{
			return FMonolithActionResult::Error(
				TEXT("Blueprint Assist formatter is not available. "
					"Install Blueprint Assist (paid marketplace plugin) and restart the editor."));
		}
		// else: "auto" mode, BA not available -- fall through silently to built-in
	}
	// --- Built-in Sugiyama formatter continues below ---

	// ========================================================================
	//  PHASE 0: PREPROCESSING — Build node list, classify, build adjacency
	// ========================================================================

	TArray<FLayoutNode> LayoutNodes;
	TArray<FLayoutEdge> LayoutEdges;
	TMap<UEdGraphNode*, int32> NodeToIndex;
	TArray<UEdGraphNode_Comment*> CommentNodes;
	TSet<UEdGraphNode*> ManagedCorridorReroutes;

	// Build node array (comments and auto-managed corridor reroutes are excluded; managed reroutes pass connectivity through).
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (!Node) continue;

		ELayoutNodeKind Kind = ClassifyNode(Node);

		if (Kind == ELayoutNodeKind::Comment)
		{
			CommentNodes.Add(Cast<UEdGraphNode_Comment>(Node));
			continue;
		}
		if (IsManagedCorridorReroute(Node))
		{
			ManagedCorridorReroutes.Add(Node);
			continue;
		}



		int32 Idx = LayoutNodes.Num();
		FLayoutNode LN;
		LN.GraphNode = Node;
		LN.Index = Idx;
		LN.OrigX = Node->NodePosX;
		LN.OrigY = Node->NodePosY;
		LN.Kind = Kind;
		EstimateNodeSize(LN);

		// Determine pinned status based on layout mode.
		// "new_only" needs the whole node set before it can decide (see the
		// overlap pass below), so it only seeds the at-origin half here.
		FString NodeName = Node->GetName();
		if (LayoutMode == TEXT("new_only"))
		{
			bool bAtOrigin = (Node->NodePosX == 0 && Node->NodePosY == 0);
			LN.bPinned = !bAtOrigin;
		}
		else if (LayoutMode == TEXT("selected"))
		{
			LN.bPinned = !SelectedNodeIds.Contains(NodeName);
		}
		// "all" mode: nothing is pinned

		NodeToIndex.Add(Node, Idx);
		LayoutNodes.Add(MoveTemp(LN));
	}

	if (LayoutNodes.Num() == 0)
	{
		auto R = MakeShared<FJsonObject>();
		R->SetBoolField(TEXT("dry_run"), bDryRun);
		R->SetStringField(TEXT("graph_path"), Graph->GetPathName());
		R->SetArrayField(TEXT("positions"), TArray<TSharedPtr<FJsonValue>>{});
		R->SetArrayField(TEXT("node_sizes"), TArray<TSharedPtr<FJsonValue>>{});
		R->SetStringField(TEXT("size_source"), SizeSource);
		R->SetStringField(TEXT("asset_path"), AssetPath);
		R->SetStringField(TEXT("graph_name"), GraphName);
		R->SetNumberField(TEXT("nodes_repositioned"), 0);
		R->SetNumberField(TEXT("total_nodes"), 0);
		R->SetNumberField(TEXT("total_edges"), 0);
		R->SetNumberField(TEXT("layers"), 0);
		R->SetStringField(TEXT("layout_mode"), LayoutMode);
		R->SetStringField(TEXT("note"), TEXT("Graph has no layoutable nodes."));
		R->SetStringField(TEXT("formatter_used"), TEXT("monolith"));
		R->SetNumberField(TEXT("overlap_count"), 0);
		return FMonolithActionResult::Success(R);
	}

	// Resolve and validate explicit semantic regions / banner references before any mutation.
	if (!ParsedRegions.IsEmpty() || BannerSpec.bPresent)
	{
		TMap<FString, int32> KeyToNodeIndex;
		for (int32 NI = 0; NI < LayoutNodes.Num(); ++NI)
		{
			UEdGraphNode* GNode = LayoutNodes[NI].GraphNode;
			KeyToNodeIndex.Add(GNode->GetName(), NI);
			if (const URigVMEdGraphNode* RigNode = Cast<URigVMEdGraphNode>(GNode))
			{
				const FString ModelName = RigNode->GetModelNodeName().ToString();
				if (!ModelName.IsEmpty()) KeyToNodeIndex.Add(ModelName, NI);
			}
			KeyToNodeIndex.Add(GNode->NodeGuid.ToString(), NI);
			KeyToNodeIndex.Add(GNode->NodeGuid.ToString(EGuidFormats::DigitsWithHyphens), NI);
		}
		TSet<FString> ExistingCommentNames;
		for (UEdGraphNode_Comment* Comment : CommentNodes)
		{
			if (Comment) ExistingCommentNames.Add(Comment->GetName());
		}

		if (BannerSpec.bPresent && !BannerSpec.CommentNodeName.IsEmpty() && !ExistingCommentNames.Contains(BannerSpec.CommentNodeName))
		{
			return FMonolithActionResult::Error(FString::Printf(
				TEXT("banner.comment_node '%s' not found in graph; no coordinates changed."), *BannerSpec.CommentNodeName));
		}

		TSet<int32> AssignedNodeSet;
		for (int32 RIdx = 0; RIdx < ParsedRegions.Num(); ++RIdx)
		{
			FExplicitRegionSpec& Spec = ParsedRegions[RIdx];
			if (!Spec.CommentNodeName.IsEmpty() && !ExistingCommentNames.Contains(Spec.CommentNodeName))
			{
				return FMonolithActionResult::Error(FString::Printf(
					TEXT("regions[%d].comment_node '%s' not found in graph; no coordinates changed."), RIdx, *Spec.CommentNodeName));
			}
			for (const FString& Key : Spec.NodeKeys)
			{
				const int32* FoundIdx = KeyToNodeIndex.Find(Key);
				if (!FoundIdx)
				{
					return FMonolithActionResult::Error(FString::Printf(
						TEXT("Unknown node '%s' in regions[%d]; no coordinates changed."), *Key, RIdx));
				}
				if (AssignedNodeSet.Contains(*FoundIdx))
				{
					return FMonolithActionResult::Error(FString::Printf(
						TEXT("Node '%s' appears in multiple regions; no coordinates changed."), *Key));
				}
				AssignedNodeSet.Add(*FoundIdx);
				Spec.NodeIndices.Add(*FoundIdx);
			}
		}
	}

	// ------------------------------------------------------------------------
	//  new_only: unpin the piles as well as the origin (issue #132)
	//
	//  "At (0,0)" alone means "unpinned only while nobody has ever given this
	//  node a position", which made new_only depend on add_node defaulting every
	//  unplaced node onto the origin. That default is what produced the
	//  unreadable piles in the first place, so the two had to move together: once
	//  add_node cascades, a purely at-origin test pins every new node and
	//  new_only reports success while moving nothing.
	//
	//  A node is treated as new if it is at the origin OR piled on another node.
	//  A pile is what needs relaying wherever it sits, and a node the user placed
	//  by hand in clear space is left exactly where they put it. Both members of
	//  an overlapping pair are freed -- there is no way to tell which of the two
	//  is the newcomer, and moving only one of them can leave the other stranded.
	// ------------------------------------------------------------------------
	if (LayoutMode == TEXT("new_only"))
	{
		TArray<MonolithBlueprintNodeGeometry::FNodeRect> Rects;
		Rects.Reserve(LayoutNodes.Num());
		for (const FLayoutNode& LN : LayoutNodes)
		{
			Rects.Add(OriginalRect(LN));
		}

		for (int32 A = 0; A < LayoutNodes.Num(); ++A)
		{
			for (int32 B = A + 1; B < LayoutNodes.Num(); ++B)
			{
				// Nothing left to learn about a pair that is already free.
				if (!LayoutNodes[A].bPinned && !LayoutNodes[B].bPinned) continue;

				if (MonolithBlueprintNodeGeometry::RectsFormPile(Rects[A], Rects[B]))
				{
					LayoutNodes[A].bPinned = false;
					LayoutNodes[B].bPinned = false;
				}
			}
		}
	}
	TMap<const UEdGraphPin*, FVector2D> PinOffsets;
	// Measure actual UE node widgets, not NodeWidth (often zero for auto-sized nodes).
	// Prepass computes Slate desired sizes at graph scale 1.0, independent of screen DPI.
	if (SizeSource == TEXT("widget"))
	{
		// Preview/PIE debug controls are not persistent graph content. In
		// particular, a SequencePlayer slider otherwise changes node height
		// when the generated-class debug map is refreshed during package reload.
		// Keep the user's debug selection intact after the detached measurement.
		UObject* PreviousDebugObject = BP->GetObjectBeingDebugged();
		if (PreviousDebugObject) BP->SetObjectBeingDebugged(nullptr);
		ON_SCOPE_EXIT
		{
			if (PreviousDebugObject) BP->SetObjectBeingDebugged(PreviousDebugObject);
		};
		// Measure real graph widgets without creating an asset editor or animation preview.
		// Batch layout must not instantiate linked animation instances just to obtain sizes.
		TSharedRef<SGraphEditor> GraphEditor = SNew(SGraphEditor).GraphToEdit(Graph).IsEditable(false);
		SGraphPanel* Panel = GraphEditor->GetGraphPanel();
		if (!Panel) return FMonolithActionResult::Error(TEXT("Graph widget is unavailable; no coordinates changed."));
		FVector2f OldView;
		float OldZoom = 1.f;
		GraphEditor->GetViewLocation(OldView, OldZoom);
		GraphEditor->SetViewLocation(OldView, 1.f);
		Panel->Update();
		FString MeasurementError;
		for (FLayoutNode& LN : LayoutNodes)
		{
			TSharedPtr<SGraphNode> Widget = Panel->GetNodeWidgetFromGuid(LN.GraphNode->NodeGuid);
			if (!Widget.IsValid()) { MeasurementError = LN.GraphNode->GetName(); break; }
			Widget->Invalidate(EInvalidateWidgetReason::Layout);
			Widget->SlatePrepass(1.f);
			const FVector2D Size = Widget->GetDesiredSize();
			if (!FMath::IsFinite(Size.X) || !FMath::IsFinite(Size.Y) || Size.X <= 0 || Size.Y <= 0)
			{ MeasurementError = LN.GraphNode->GetName(); break; }
			LN.EstWidth = FMath::CeilToFloat(Size.X);
			LN.EstHeight = FMath::CeilToFloat(Size.Y);
			// Arrange the detached widget at 1:1 and measure pin ICON centers. A
			// prepass alone supplies sizes but not cached screen-space geometry.
			TArray<TSharedRef<SWidget>> Pins;
			Widget->GetPins(Pins);
			TSet<TSharedRef<SWidget>> Images;
			TMap<const UEdGraphPin*, TSharedRef<SWidget>> PinImages;
			for (const TSharedRef<SWidget>& PinWidget : Pins)
			{
				TSharedRef<SGraphPin> Pin = StaticCastSharedRef<SGraphPin>(PinWidget);
				if (Pin->GetPinObj() && Pin->GetPinImageWidget().IsValid())
				{
					TSharedRef<SWidget> Image = Pin->GetPinImageWidget().ToSharedRef();
					Images.Add(Image);
					PinImages.Add(Pin->GetPinObj(), Image);
				}
			}
			const FGeometry Geometry = FGeometry::MakeRoot(Size, FSlateLayoutTransform());
			TMap<TSharedRef<SWidget>, FArrangedWidget> Arranged;
			MeasureDescendantWidgets(Widget.ToSharedRef(), Geometry, Images, Arranged);
			for (const auto& Pair : PinImages)
			{
				if (const FArrangedWidget* Found = Arranged.Find(Pair.Value))
					PinOffsets.Add(Pair.Key, FVector2D(Geometry.AbsoluteToLocal(
						Found->Geometry.LocalToAbsolute(Found->Geometry.GetLocalSize()/2))));
			}
		}
		GraphEditor->SetViewLocation(OldView, OldZoom);
		if (!MeasurementError.IsEmpty()) return FMonolithActionResult::Error(FString::Printf(
			TEXT("Node widget size not ready for '%s'; retry after the editor has rendered the graph. No coordinates changed."), *MeasurementError));
	}
	TArray<TSharedPtr<FJsonValue>> NodeSizes;
	for (const FLayoutNode& LN : LayoutNodes)
	{
		auto Size = MakeShared<FJsonObject>();
		Size->SetStringField(TEXT("node_id"), LN.GraphNode->GetName());
		Size->SetStringField(TEXT("node_guid"), LN.GraphNode->NodeGuid.ToString());
		Size->SetNumberField(TEXT("width"), LN.EstWidth);
		Size->SetNumberField(TEXT("height"), LN.EstHeight);
		Size->SetNumberField(TEXT("original_x"), LN.OrigX);
		Size->SetNumberField(TEXT("original_y"), LN.OrigY);
		TArray<TSharedPtr<FJsonValue>> Pins;
		for (const UEdGraphPin* Pin : LN.GraphNode->Pins)
		{
			if (!Pin) continue;
			if (const FVector2D* Offset = PinOffsets.Find(Pin))
			{
				auto P = MakeShared<FJsonObject>();
				P->SetStringField(TEXT("name"), Pin->PinName.ToString());
				P->SetStringField(TEXT("direction"), Pin->Direction == EGPD_Output ? TEXT("output") : TEXT("input"));
				P->SetNumberField(TEXT("x"), Offset->X);
				P->SetNumberField(TEXT("y"), Offset->Y);
				Pins.Add(MakeShared<FJsonValueObject>(P));
			}
		}
		Size->SetArrayField(TEXT("pin_offsets"), Pins);
		NodeSizes.Add(MakeShared<FJsonValueObject>(Size));
	}

	// Build edges from pin connections
	for (int32 NI = 0; NI < LayoutNodes.Num(); NI++)
	{
		UEdGraphNode* Node = LayoutNodes[NI].GraphNode;
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			// Hidden presentation does not remove a real dependency (notably state transitions).
			if (!Pin || Pin->Direction != EGPD_Output) continue;

			bool bExec = IsExecPin(Pin);
			const bool bPose = Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Struct
				&& Pin->PinType.PinSubCategoryObject.IsValid()
				&& Pin->PinType.PinSubCategoryObject->GetName().Contains(TEXT("PoseLink"));
			int32 Weight = (bExec || bPose) ? 5 : 1;

			for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
			{
				if (!LinkedPin) continue;

				// Pass through auto-managed corridor reroute chains to recover the real downstream logical pin(s).
				TArray<const UEdGraphPin*> ResolvedTargets;
				UEdGraphNode* InitialTarget = LinkedPin->GetOwningNode();
				if (InitialTarget && ManagedCorridorReroutes.Contains(InitialTarget))
				{
					TSet<UEdGraphNode*> VisitedReroutes;
					TArray<UEdGraphNode*> Queue;
					Queue.Add(InitialTarget);
					for (int32 QIdx = 0; QIdx < Queue.Num(); ++QIdx)
					{
						UEdGraphNode* RNode = Queue[QIdx];
						if (!RNode || VisitedReroutes.Contains(RNode)) continue;
						VisitedReroutes.Add(RNode);
						for (const UEdGraphPin* RPin : RNode->Pins)
						{
							if (!RPin || RPin->Direction != EGPD_Output) continue;
							for (const UEdGraphPin* NextPin : RPin->LinkedTo)
							{
								if (!NextPin) continue;
								UEdGraphNode* NextNode = NextPin->GetOwningNode();
								if (!NextNode) continue;
								if (ManagedCorridorReroutes.Contains(NextNode))
								{
									Queue.Add(NextNode);
								}
								else
								{
									ResolvedTargets.Add(NextPin);
								}
							}
						}
					}
				}
				else
				{
					ResolvedTargets.Add(LinkedPin);
				}

				for (const UEdGraphPin* TargetPin : ResolvedTargets)
				{
					if (!TargetPin) continue;
					UEdGraphNode* TargetNode = TargetPin->GetOwningNode();
					if (!TargetNode) continue;

					int32* TargetIdx = NodeToIndex.Find(TargetNode);
					if (!TargetIdx) continue; // Target is a comment or non-layout node

					// Avoid duplicate edges
					bool bDuplicate = false;
					for (int32 EI : LayoutNodes[NI].OutEdges)
					{
						if (LayoutEdges[EI].ToNode == *TargetIdx && LayoutEdges[EI].FromPin == Pin
							&& LayoutEdges[EI].ToPin == TargetPin)
						{
							// Upgrade weight if this is an exec edge on an existing data edge
							if (Weight > LayoutEdges[EI].Weight) LayoutEdges[EI].Weight = Weight;
							bDuplicate = true;
							break;
						}
					}
					if (bDuplicate) continue;

					int32 EdgeIdx = LayoutEdges.Num();
					FLayoutEdge E;
					E.FromNode = NI;
					E.ToNode = *TargetIdx;
					E.Weight = Weight;
					E.bReversed = false;
					E.FromPin = Pin;
					E.ToPin = TargetPin;

					LayoutNodes[NI].OutEdges.Add(EdgeIdx);
					LayoutNodes[*TargetIdx].InEdges.Add(EdgeIdx);
					LayoutEdges.Add(E);
				}
			}
		}
	}

	// ========================================================================
	//  PHASE 1: CYCLE BREAKING — DFS, mark back-edges
	// ========================================================================

	{
		enum class EDFSState : uint8 { White, Gray, Black };
		TArray<EDFSState> State;
		State.SetNumZeroed(LayoutNodes.Num());

		// DFS function (iterative to avoid stack overflow on huge graphs)
		TArray<TPair<int32, int32>> Stack; // (nodeIndex, outEdgeIterator)

		auto DFSFrom = [&](int32 StartIdx)
		{
			Stack.Reset();
			Stack.Push(TPair<int32, int32>(StartIdx, 0));
			State[StartIdx] = EDFSState::Gray;

			while (Stack.Num() > 0)
			{
				auto& Top = Stack.Last();
				int32 CurNode = Top.Key;
				int32& EdgeIter = Top.Value;

				if (EdgeIter >= LayoutNodes[CurNode].OutEdges.Num())
				{
					State[CurNode] = EDFSState::Black;
					Stack.Pop(EAllowShrinking::No);
					continue;
				}

				int32 EdgeIdx = LayoutNodes[CurNode].OutEdges[EdgeIter];
				EdgeIter++;

				FLayoutEdge& Edge = LayoutEdges[EdgeIdx];
				int32 Neighbor = Edge.ToNode;

				if (State[Neighbor] == EDFSState::Gray)
				{
					// Back-edge — reverse it logically
					Edge.bReversed = true;
					// Swap adjacency: move from OutEdges of From / InEdges of To
					// to reverse direction conceptually (but keep in same arrays, flag handles it)
				}
				else if (State[Neighbor] == EDFSState::White)
				{
					State[Neighbor] = EDFSState::Gray;
					Stack.Push(TPair<int32, int32>(Neighbor, 0));
				}
			}
		};

		// Start from all entry nodes first
		for (int32 i = 0; i < LayoutNodes.Num(); i++)
		{
			if (LayoutNodes[i].Kind == ELayoutNodeKind::Entry && State[i] == EDFSState::White)
			{
				DFSFrom(i);
			}
		}
		// Then catch any remaining unvisited nodes
		for (int32 i = 0; i < LayoutNodes.Num(); i++)
		{
			if (State[i] == EDFSState::White)
			{
				DFSFrom(i);
			}
		}
	}


	// PHASE 2: topological longest-path layering, including pure/Pose graphs.
	// DFS back edges are excluded from ordering only; real Pin links never change.
	{
		TArray<int32> InDegree;
		InDegree.Init(0, LayoutNodes.Num());
		for (FLayoutNode& LN : LayoutNodes) LN.Layer = 0;
		for (const FLayoutEdge& E : LayoutEdges)
			if (!E.bReversed) ++InDegree[E.ToNode];
		TArray<int32> Queue;
		for (int32 I = 0; I < InDegree.Num(); ++I)
			if (InDegree[I] == 0) Queue.Add(I);
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			const int32 I = Queue[Head];
			for (int32 EI : LayoutNodes[I].OutEdges)
			{
				const FLayoutEdge& E = LayoutEdges[EI];
				if (E.bReversed) continue;
				LayoutNodes[E.ToNode].Layer = FMath::Max(LayoutNodes[E.ToNode].Layer, LayoutNodes[I].Layer + 1);
				if (--InDegree[E.ToNode] == 0) Queue.Add(E.ToNode);
			}
		}
		if (Queue.Num() != LayoutNodes.Num())
			return FMonolithActionResult::Error(TEXT("Layout graph contains an unresolved cycle; no changes applied."));
		// Schedule pure feeders as late as possible, immediately before their
		// earliest consumer. Shared feeders stay single nodes; exec anchors stay put.
		for (int32 Q = Queue.Num() - 1; Q >= 0; --Q)
		{
			FLayoutNode& LN = LayoutNodes[Queue[Q]];
			// Only K2 pure/data nodes are movable feeders. Anim state, conduit,
			// transition, and pose nodes also have no K2 exec pins, but moving them
			// here can invalidate the topological layering established above and
			// turn both halves of one state-machine back edge into backward links.
			if (!Cast<UK2Node>(LN.GraphNode) || HasExecPins(LN.GraphNode)) continue;
			int32 ConsumerLayer = MAX_int32;
			for (int32 EI : LN.OutEdges)
			{
				const FLayoutEdge& E = LayoutEdges[EI];
				if (!E.bReversed) ConsumerLayer = FMath::Min(ConsumerLayer, LayoutNodes[E.ToNode].Layer);
			}
			if (ConsumerLayer != MAX_int32) LN.Layer = FMath::Max(LN.Layer, ConsumerLayer - 1);
		}
	}

	// ========================================================================
	//  Build layer arrays
	// ========================================================================

	int32 MaxLayer = 0;
	for (const FLayoutNode& LN : LayoutNodes)
	{
		MaxLayer = FMath::Max(MaxLayer, LN.Layer);
	}

	TArray<TArray<int32>> Layers;
	Layers.SetNum(MaxLayer + 1);
	for (int32 i = 0; i < LayoutNodes.Num(); i++)
	{
		Layers[LayoutNodes[i].Layer].Add(i);
		LayoutNodes[i].OrderInLayer = Layers[LayoutNodes[i].Layer].Num() - 1;
	}

	// ========================================================================
	//  PHASE 3: CROSSING MINIMIZATION (Barycenter + Greedy Switch)
	// ========================================================================

	auto ComputeBarycenter = [&](int32 NodeIdx, int32 AdjacentLayerIdx, bool bLookLeft)
	{
		const FLayoutNode& LN = LayoutNodes[NodeIdx];
		float WeightedSum = 0.f;
		float TotalWeight = 0.f;

		auto ProcessEdge = [&](int32 NeighborIdx, int32 Weight)
		{
			if (LayoutNodes[NeighborIdx].Layer == AdjacentLayerIdx)
			{
				WeightedSum += LayoutNodes[NeighborIdx].OrderInLayer * Weight;
				TotalWeight += Weight;
			}
		};

		if (bLookLeft)
		{
			// Look at predecessors (in-edges)
			for (int32 EI : LN.InEdges)
			{
				const FLayoutEdge& E = LayoutEdges[EI];
				int32 NeighborIdx = E.bReversed ? E.ToNode : E.FromNode;
				ProcessEdge(NeighborIdx, E.Weight);
			}
			// Reversed out-edges also point "left"
			for (int32 EI : LN.OutEdges)
			{
				const FLayoutEdge& E = LayoutEdges[EI];
				if (E.bReversed)
				{
					ProcessEdge(E.ToNode, E.Weight);
				}
			}
		}
		else
		{
			// Look at successors (out-edges)
			for (int32 EI : LN.OutEdges)
			{
				const FLayoutEdge& E = LayoutEdges[EI];
				if (E.bReversed) continue;
				ProcessEdge(E.ToNode, E.Weight);
			}
			// Reversed in-edges also point "right"
			for (int32 EI : LN.InEdges)
			{
				const FLayoutEdge& E = LayoutEdges[EI];
				if (E.bReversed)
				{
					ProcessEdge(E.FromNode, E.Weight);
				}
			}
		}

		return (TotalWeight > 0.f) ? (WeightedSum / TotalWeight) : (float)LN.OrderInLayer;
	};

	// 24 iterations alternating up/down sweeps
	for (int32 Iter = 0; Iter < 24; Iter++)
	{
		bool bDownSweep = (Iter % 2 == 0);

		if (bDownSweep)
		{
			// Sweep layers left to right (0 -> MaxLayer)
			for (int32 LayerIdx = 1; LayerIdx <= MaxLayer; LayerIdx++)
			{
				TArray<int32>& Layer = Layers[LayerIdx];

				// Compute barycenters relative to layer to the left
				for (int32 NI : Layer)
				{
					LayoutNodes[NI].Barycenter = ComputeBarycenter(NI, LayerIdx - 1, /*bLookLeft=*/ true);
				}

				// Sort by barycenter
				Layer.StableSort([&](int32 A, int32 B)
				{
					return LayoutNodes[A].Barycenter < LayoutNodes[B].Barycenter;
				});

				// Update OrderInLayer
				for (int32 i = 0; i < Layer.Num(); i++)
				{
					LayoutNodes[Layer[i]].OrderInLayer = i;
				}
			}
		}
		else
		{
			// Sweep layers right to left (MaxLayer -> 0)
			for (int32 LayerIdx = MaxLayer - 1; LayerIdx >= 0; LayerIdx--)
			{
				TArray<int32>& Layer = Layers[LayerIdx];

				// Compute barycenters relative to layer to the right
				for (int32 NI : Layer)
				{
					LayoutNodes[NI].Barycenter = ComputeBarycenter(NI, LayerIdx + 1, /*bLookLeft=*/ false);
				}

				Layer.StableSort([&](int32 A, int32 B)
				{
					return LayoutNodes[A].Barycenter < LayoutNodes[B].Barycenter;
				});

				for (int32 i = 0; i < Layer.Num(); i++)
				{
					LayoutNodes[Layer[i]].OrderInLayer = i;
				}
			}
		}

		// Greedy adjacent swap pass on each layer
		for (int32 LayerIdx = 0; LayerIdx <= MaxLayer; LayerIdx++)
		{
			TArray<int32>& Layer = Layers[LayerIdx];
			if (Layer.Num() < 2) continue;

			// Determine which adjacent layer to count crossings against
			int32 AdjLayer = (LayerIdx < MaxLayer) ? LayerIdx + 1 : LayerIdx - 1;
			if (AdjLayer < 0 || AdjLayer > MaxLayer) continue;

			for (int32 i = 0; i < Layer.Num() - 1; i++)
			{
				int32 CrossBefore = CountCrossings(Layer, Layers[AdjLayer], LayoutNodes, LayoutEdges);

				// Try swap
				Swap(Layer[i], Layer[i + 1]);
				LayoutNodes[Layer[i]].OrderInLayer = i;
				LayoutNodes[Layer[i + 1]].OrderInLayer = i + 1;

				int32 CrossAfter = CountCrossings(Layer, Layers[AdjLayer], LayoutNodes, LayoutEdges);

				if (CrossAfter >= CrossBefore)
				{
					// Revert swap
					Swap(Layer[i], Layer[i + 1]);
					LayoutNodes[Layer[i]].OrderInLayer = i;
					LayoutNodes[Layer[i + 1]].OrderInLayer = i + 1;
				}
			}
		}
	}

	// ========================================================================
	//  PHASE 4: COORDINATE ASSIGNMENT
	// ========================================================================

	bool bStateMachineLayout = false;
	bool bDidWrap = false;
	int32 WrappedRowCount = 1;
	int32 WrappedRegionCount = 1;
	int32 TopYOffset = 50;
	int32 ComputedBannerHeight = 0;
	TMap<UEdGraphNode_Comment*, TArray<int32>> CommentToRegionNodes;
	TArray<UEdGraphNode_Comment*> EmptyBannerComments;
	std::vector<MonolithDataflowLayout::RegionBox> WrappedRegionBoxes;
	const bool bHasExplicitRegions = !ParsedRegions.IsEmpty();
	{
		int32 X = 0;
		for (int32 LayerIdx = 0; LayerIdx <= MaxLayer; LayerIdx++)
		{
			const TArray<int32>& Layer = Layers[LayerIdx];
			int32 ColumnWidth = 0;
			float CurY = 0.f;

			for (int32 i = 0; i < Layer.Num(); i++)
			{
				FLayoutNode& LN = LayoutNodes[Layer[i]];
				LN.FinalX = X;
				LN.FinalY = (int32)CurY;
				CurY += LN.EstHeight + VSpacing;
				ColumnWidth = FMath::Max(ColumnWidth, FMath::CeilToInt(LN.EstWidth));
			}
			X += FMath::Max(HSpacing, ColumnWidth + 80);
		}

		// Vertical alignment pass: for each node, try to center it on the average Y
		// of its connected predecessors (if that doesn't cause overlap)
		for (int32 LayerIdx = 1; LayerIdx <= MaxLayer; LayerIdx++)
		{
			const TArray<int32>& Layer = Layers[LayerIdx];
			for (int32 i = 0; i < Layer.Num(); i++)
			{
				FLayoutNode& LN = LayoutNodes[Layer[i]];

				// Compute average Y of predecessors
				float SumY = 0.f;
				int32 PredCount = 0;
				for (int32 EI : LN.InEdges)
				{
					const FLayoutEdge& E = LayoutEdges[EI];
					int32 PredIdx = E.bReversed ? E.ToNode : E.FromNode;
					SumY += LayoutNodes[PredIdx].FinalY;
					PredCount++;
				}

				if (PredCount == 0) continue;

				int32 DesiredY = (int32)(SumY / PredCount);

				// Clamp: don't go above the bottom of the node above us
				if (i > 0)
				{
					FLayoutNode& Above = LayoutNodes[Layer[i - 1]];
					int32 MinY = Above.FinalY + (int32)Above.EstHeight + VSpacing;
					DesiredY = FMath::Max(DesiredY, MinY);
				}

				// Do not push the rest of a column downward just to align one node.
				// The previous pass allowed unbounded vertical drift on large graphs.
				if (i + 1 < Layer.Num())
				{
					const FLayoutNode& Below = LayoutNodes[Layer[i + 1]];
					DesiredY = FMath::Min(DesiredY, Below.FinalY - (int32)LN.EstHeight - VSpacing);
				}
				LN.FinalY = DesiredY;
			}
		}

		// UE state machines are not dataflow graphs: transitions are edge widgets,
		// not full-size processing boxes. Use hop distance from entry for states.
		auto IsClass = [](const UObject* Object, const TCHAR* Name)
		{
			for (const UClass* C = Object->GetClass(); C; C = C->GetSuperClass())
				if (C->GetFName() == FName(Name)) return true;
			return false;
		};
		bStateMachineLayout = IsClass(Graph, TEXT("AnimationStateMachineGraph"));
		if (bStateMachineLayout)
		{
			TArray<bool> Transition;
			TArray<int32> Depth, Queue, Rows;
			Transition.Init(false, LayoutNodes.Num());
			Depth.Init(INDEX_NONE, LayoutNodes.Num());
			Rows.Init(0, LayoutNodes.Num() + 1);
			int32 StateWidth = HSpacing, StateHeight = VSpacing + 100;
			for (int32 I = 0; I < LayoutNodes.Num(); ++I)
			{
				Transition[I] = IsClass(LayoutNodes[I].GraphNode, TEXT("AnimStateTransitionNode"));
				if (!Transition[I])
				{
					StateWidth = FMath::Max(StateWidth, (int32)LayoutNodes[I].EstWidth + 120);
					StateHeight = FMath::Max(StateHeight, (int32)LayoutNodes[I].EstHeight + VSpacing);
				}
				if (IsClass(LayoutNodes[I].GraphNode, TEXT("AnimStateEntryNode"))) { Depth[I] = 0; Queue.Add(I); }
			}
			auto Visit = [&](int32 From, int32 To)
			{
				if (!Transition[To] && Depth[To] == INDEX_NONE) { Depth[To] = Depth[From] + 1; Queue.Add(To); }
			};
			int32 Head = 0;
			for (int32 Seed = -1; Seed < LayoutNodes.Num(); ++Seed)
			{
				if (Seed >= 0 && !Transition[Seed] && Depth[Seed] == INDEX_NONE) { Depth[Seed] = 0; Queue.Add(Seed); }
				while (Head < Queue.Num())
				{
					const int32 I = Queue[Head++];
					for (int32 EI : LayoutNodes[I].OutEdges)
					{
						const int32 To = LayoutEdges[EI].ToNode;
						if (Transition[To]) { for (int32 Next : LayoutNodes[To].OutEdges) Visit(I, LayoutEdges[Next].ToNode); }
						else Visit(I, To);
					}
				}
			}
			for (int32 I : Queue)
			{
				LayoutNodes[I].FinalX = Depth[I] * StateWidth;
				LayoutNodes[I].FinalY = Rows[Depth[I]]++ * StateHeight;
			}
			struct FPlacedRect
			{
				int32 X = 0;
				int32 Y = 0;
				int32 Width = 0;
				int32 Height = 0;
			};
			TArray<FPlacedRect> Occupied;
			for (int32 I = 0; I < LayoutNodes.Num(); ++I)
			{
				if (Transition[I]) continue;
				const FLayoutNode& Node = LayoutNodes[I];
				Occupied.Add({Node.FinalX, Node.FinalY,
					FMath::CeilToInt(Node.EstWidth), FMath::CeilToInt(Node.EstHeight)});
			}
			auto FitsWithoutOverlap = [&](int32 X, int32 Y, int32 Width, int32 Height)
			{
				constexpr int32 Clearance = 16;
				for (const FPlacedRect& Other : Occupied)
				{
					if (X < Other.X + Other.Width + Clearance
						&& Other.X < X + Width + Clearance
						&& Y < Other.Y + Other.Height + Clearance
						&& Other.Y < Y + Height + Clearance)
					{
						return false;
					}
				}
				return true;
			};
			for (int32 I = 0; I < LayoutNodes.Num(); ++I)
			{
				if (!Transition[I] || LayoutNodes[I].InEdges.IsEmpty() || LayoutNodes[I].OutEdges.IsEmpty()) continue;
				const int32 From = LayoutEdges[LayoutNodes[I].InEdges[0]].FromNode;
				const int32 To = LayoutEdges[LayoutNodes[I].OutEdges[0]].ToNode;
				FLayoutNode& TransitionNode = LayoutNodes[I];
				const FLayoutNode& FromNode = LayoutNodes[From];
				const FLayoutNode& ToNode = LayoutNodes[To];
				const int32 Width = FMath::CeilToInt(TransitionNode.EstWidth);
				const int32 Height = FMath::CeilToInt(TransitionNode.EstHeight);
				const int32 FromCenterX = FromNode.FinalX + FMath::CeilToInt(FromNode.EstWidth) / 2;
				const int32 FromCenterY = FromNode.FinalY + FMath::CeilToInt(FromNode.EstHeight) / 2;
				const int32 ToCenterX = ToNode.FinalX + FMath::CeilToInt(ToNode.EstWidth) / 2;
				const int32 ToCenterY = ToNode.FinalY + FMath::CeilToInt(ToNode.EstHeight) / 2;
				const int32 IdealX = (FromCenterX + ToCenterX) / 2 - Width / 2;
				const int32 IdealY = (FromCenterY + ToCenterY) / 2 - Height / 2;
				const bool bHorizontalEdge = FMath::Abs(ToCenterX - FromCenterX) >= FMath::Abs(ToCenterY - FromCenterY);
				const int32 CellX = FMath::Max(64, Width + 24);
				const int32 CellY = FMath::Max(64, Height + 24);
				bool bPlaced = false;
				auto TryOffset = [&](const FIntPoint& Offset)
				{
					const int32 CandidateX = IdealX + Offset.X * CellX;
					const int32 CandidateY = IdealY + Offset.Y * CellY;
					if (!FitsWithoutOverlap(CandidateX, CandidateY, Width, Height)) return false;
					TransitionNode.FinalX = CandidateX;
					TransitionNode.FinalY = CandidateY;
					Occupied.Add({CandidateX, CandidateY, Width, Height});
					return true;
				};
				// Exhaust the perpendicular lanes first. Moving along the logical edge can
				// put the widget beyond one of its endpoint states and creates a visually
				// misleading reversed segment even when rectangles do not overlap.
				for (int32 Lane = 0; Lane <= 64 && !bPlaced; ++Lane)
				{
					if (Lane == 0)
					{
						bPlaced = TryOffset(FIntPoint::ZeroValue);
					}
					else
					{
						const FIntPoint Positive = bHorizontalEdge ? FIntPoint(0, Lane) : FIntPoint(Lane, 0);
						const FIntPoint Negative = bHorizontalEdge ? FIntPoint(0, -Lane) : FIntPoint(-Lane, 0);
						bPlaced = TryOffset(Positive) || TryOffset(Negative);
					}
				}
				// Search deterministic rectangular rings around the ideal edge midpoint.
				// This is a bounded fallback for unusually saturated perpendicular lanes.
				for (int32 Ring = 1; Ring <= 64 && !bPlaced; ++Ring)
				{
					TArray<FIntPoint> RingOffsets;
					for (int32 Parallel = -(Ring - 1); Parallel <= Ring - 1; ++Parallel)
					{
						RingOffsets.Add(bHorizontalEdge ? FIntPoint(Parallel, Ring) : FIntPoint(Ring, Parallel));
						RingOffsets.Add(bHorizontalEdge ? FIntPoint(Parallel, -Ring) : FIntPoint(-Ring, Parallel));
					}
					for (int32 Perpendicular : {Ring, -Ring})
					{
						RingOffsets.Add(bHorizontalEdge ? FIntPoint(Ring, Perpendicular) : FIntPoint(Perpendicular, Ring));
						RingOffsets.Add(bHorizontalEdge ? FIntPoint(-Ring, Perpendicular) : FIntPoint(Perpendicular, -Ring));
					}
					for (const FIntPoint& Offset : RingOffsets)
					{
						if (TryOffset(Offset)) { bPlaced = true; break; }
					}
				}
				if (!bPlaced)
				{
					return FMonolithActionResult::Error(FString::Printf(
						TEXT("State-machine transition %s could not be placed without overlap. No coordinates changed."),
						*TransitionNode.GraphNode->GetName()));
				}
			}
		}

		const bool bWantWrap = !bStateMachineLayout && LayoutMode == TEXT("all") && (
			(MaxWidth > 0.0 && WrapMode != TEXT("none") && LayoutNodes.Num() > 1) ||
			(bHasExplicitRegions && LayoutNodes.Num() >= 1));

		if (BannerSpec.bPresent)
		{
			ComputedBannerHeight = FMath::Max(96, EstimateCommentHeaderHeight(BannerSpec.Title, BannerSpec.FontSize) + 28);
			TopYOffset = 50 + ComputedBannerHeight + 40;
		}

		if (!bStateMachineLayout && LayoutMode == TEXT("all"))
		{
			std::vector<MonolithDataflowLayout::Node> Nodes;
			std::vector<MonolithDataflowLayout::Edge> Edges;
			for (const FLayoutNode& LN : LayoutNodes)
				Nodes.push_back({LN.EstWidth, LN.EstHeight, LN.Layer});
			for (const FLayoutEdge& E : LayoutEdges)
			{
				if (E.bReversed) continue;
				const FVector2D* From = PinOffsets.Find(E.FromPin);
				const FVector2D* To = PinOffsets.Find(E.ToPin);
				const FVector2D A = From ? *From : FVector2D(LayoutNodes[E.FromNode].EstWidth, LayoutNodes[E.FromNode].EstHeight/2);
				const FVector2D B = To ? *To : FVector2D(0, LayoutNodes[E.ToNode].EstHeight/2);
				Edges.push_back({E.FromNode, E.ToNode, static_cast<double>(E.Weight), A.X, A.Y, B.X, B.Y});
			}

			std::vector<std::vector<int>> ExplicitRegions;
			MonolithDataflowLayout::WrappedConfig WrapCfg;
			if (bWantWrap)
			{
				WrapCfg.MaxWidth = MaxWidth;
				WrapCfg.Horizontal = HSpacing;
				WrapCfg.Vertical = VSpacing;
				WrapCfg.RegionSpacing = RegionSpacing;
				WrapCfg.RowSpacing = RowSpacing;

				if (bHasExplicitRegions)
				{
					TMap<int32, int32> NodeToRegion;
					ExplicitRegions.resize(ParsedRegions.Num());
					int32 MaxHeader = 76;
					for (int32 R = 0; R < ParsedRegions.Num(); ++R)
					{
						const FExplicitRegionSpec& Spec = ParsedRegions[R];
						if (!Spec.Title.IsEmpty())
						{
							MaxHeader = FMath::Max(MaxHeader, EstimateCommentHeaderHeight(Spec.Title, Spec.FontSize));
						}
						for (int32 NI : Spec.NodeIndices)
						{
							ExplicitRegions[R].push_back(NI);
							NodeToRegion.Add(NI, R);
						}
					}
					// Attach any unmentioned nodes to a directly connected neighbor's region so none are lost or overlap.
					std::vector<int> OrphanNodes;
					for (int32 NI = 0; NI < LayoutNodes.Num(); ++NI)
					{
						if (NodeToRegion.Contains(NI)) continue;
						int32 TargetRegion = -1;
						for (int32 EI : LayoutNodes[NI].OutEdges)
						{
							if (const int32* Found = NodeToRegion.Find(LayoutEdges[EI].ToNode)) { TargetRegion = *Found; break; }
						}
						if (TargetRegion < 0)
						{
							for (int32 EI : LayoutNodes[NI].InEdges)
							{
								if (const int32* Found = NodeToRegion.Find(LayoutEdges[EI].FromNode)) { TargetRegion = *Found; break; }
							}
						}
						if (TargetRegion >= 0)
						{
							ExplicitRegions[TargetRegion].push_back(NI);
							NodeToRegion.Add(NI, TargetRegion);
							ParsedRegions[TargetRegion].NodeIndices.Add(NI);
						}
						else
						{
							OrphanNodes.push_back(NI);
						}
					}
					if (!OrphanNodes.empty()) ExplicitRegions.push_back(std::move(OrphanNodes));

					WrapCfg.bReserveCommentFrames = true;
					WrapCfg.RegionPadTop = static_cast<double>(MaxHeader);
					WrapCfg.bSplitOversizedRegions = false;
				}
				// Extract non-overlapping semantic comment regions when wrap_mode is 'auto' or 'comments'.
				else if ((WrapMode == TEXT("auto") || WrapMode == TEXT("comments")) && !CommentNodes.IsEmpty())
				{
					TMap<UEdGraphNode_Comment*, int64> CommentAreas;
					TMap<UEdGraphNode_Comment*, int32> RawContainedCounts;
					for (UEdGraphNode_Comment* Comment : CommentNodes)
					{
						if (!Comment) continue;
						CommentAreas.Add(Comment, static_cast<int64>(FMath::Max(1, Comment->NodeWidth)) * static_cast<int64>(FMath::Max(1, Comment->NodeHeight)));
						int32 Cnt = 0;
						for (const FLayoutNode& LN : LayoutNodes)
						{
							if (LN.OrigX >= Comment->NodePosX && LN.OrigX <= Comment->NodePosX + Comment->NodeWidth &&
								LN.OrigY >= Comment->NodePosY && LN.OrigY <= Comment->NodePosY + Comment->NodeHeight)
							{
								++Cnt;
							}
						}
						RawContainedCounts.Add(Comment, Cnt);
					}

					// Assign each node to its smallest enclosing comment that does not swallow the entire graph.
					TArray<int32> Unassigned;
					for (int32 NI = 0; NI < LayoutNodes.Num(); ++NI)
					{
						const FLayoutNode& LN = LayoutNodes[NI];
						UEdGraphNode_Comment* BestComment = nullptr;
						int64 BestArea = MAX_int64;
						for (UEdGraphNode_Comment* Comment : CommentNodes)
						{
							if (!Comment) continue;
							const int32 RawCnt = RawContainedCounts.FindRef(Comment);
							if (RawCnt == 0 || RawCnt >= LayoutNodes.Num()) continue;
							if (LN.OrigX >= Comment->NodePosX && LN.OrigX <= Comment->NodePosX + Comment->NodeWidth &&
								LN.OrigY >= Comment->NodePosY && LN.OrigY <= Comment->NodePosY + Comment->NodeHeight)
							{
								const int64 Area = CommentAreas.FindRef(Comment);
								if (Area < BestArea)
								{
									BestArea = Area;
									BestComment = Comment;
								}
							}
						}
						if (BestComment)
						{
							CommentToRegionNodes.FindOrAdd(BestComment).Add(NI);
						}
						else
						{
							Unassigned.Add(NI);
						}
					}

					// Record empty comments as potential overview banners (placed cleanly above Row 1).
					for (UEdGraphNode_Comment* Comment : CommentNodes)
					{
						if (Comment && RawContainedCounts.FindRef(Comment) == 0)
						{
							EmptyBannerComments.Add(Comment);
						}
					}

					const bool bUseCommentRegions = (WrapMode == TEXT("comments") && CommentToRegionNodes.Num() >= 1)
						|| (WrapMode == TEXT("auto") && CommentToRegionNodes.Num() >= 2);

					if (bUseCommentRegions)
					{
						// Order comment regions by topological flow (min node layer), tie-breaking by original Y then X.
						TArray<UEdGraphNode_Comment*> OrderedComments;
						CommentToRegionNodes.GetKeys(OrderedComments);
						TMap<UEdGraphNode_Comment*, int32> RegionMinLayer;
						for (UEdGraphNode_Comment* C : OrderedComments)
						{
							int32 MinL = MAX_int32;
							for (int32 NI : CommentToRegionNodes[C]) MinL = FMath::Min(MinL, LayoutNodes[NI].Layer);
							RegionMinLayer.Add(C, MinL);
						}
						OrderedComments.Sort([&](const UEdGraphNode_Comment& A, const UEdGraphNode_Comment& B)
						{
							const int32 LA = RegionMinLayer.FindRef(&A);
							const int32 LB = RegionMinLayer.FindRef(&B);
							if (LA != LB) return LA < LB;
							if (A.NodePosY != B.NodePosY) return A.NodePosY < B.NodePosY;
							return A.NodePosX < B.NodePosX;
						});

						TMap<int32, int32> NodeToRegion;
						ExplicitRegions.resize(OrderedComments.Num());
						int32 MaxHeader = 76;
						for (int32 R = 0; R < OrderedComments.Num(); ++R)
						{
							UEdGraphNode_Comment* C = OrderedComments[R];
							MaxHeader = FMath::Max(MaxHeader, EstimateCommentHeaderHeight(C->NodeComment, C->FontSize));
							for (int32 NI : CommentToRegionNodes[C])
							{
								ExplicitRegions[R].push_back(NI);
								NodeToRegion.Add(NI, R);
							}
						}
						// Attach any unboxed nodes to the region of a directly connected neighbor, else a trailing region.
						std::vector<int> OrphanNodes;
						for (int32 NI : Unassigned)
						{
							int32 TargetRegion = -1;
							for (int32 EI : LayoutNodes[NI].OutEdges)
							{
								if (const int32* Found = NodeToRegion.Find(LayoutEdges[EI].ToNode)) { TargetRegion = *Found; break; }
							}
							if (TargetRegion < 0)
							{
								for (int32 EI : LayoutNodes[NI].InEdges)
								{
									if (const int32* Found = NodeToRegion.Find(LayoutEdges[EI].FromNode)) { TargetRegion = *Found; break; }
								}
							}
							if (TargetRegion >= 0)
							{
								ExplicitRegions[TargetRegion].push_back(NI);
								NodeToRegion.Add(NI, TargetRegion);
								CommentToRegionNodes.FindOrAdd(OrderedComments[TargetRegion]).Add(NI);
							}
							else
							{
								OrphanNodes.push_back(NI);
							}
						}
						if (!OrphanNodes.empty()) ExplicitRegions.push_back(std::move(OrphanNodes));

						WrapCfg.bReserveCommentFrames = true;
						WrapCfg.RegionPadTop = static_cast<double>(MaxHeader);
						// Keep explicit semantic comment regions intact unless in 'auto' mode and severely oversized.
						WrapCfg.bSplitOversizedRegions = (WrapMode != TEXT("comments"));
					}
					else
					{
						CommentToRegionNodes.Reset();
					}
				}

				if (!BannerSpec.bPresent && !bReplaceExistingComments && !EmptyBannerComments.IsEmpty())
				{
					EmptyBannerComments.Sort([](const UEdGraphNode_Comment& A, const UEdGraphNode_Comment& B)
					{
						if (A.NodePosY != B.NodePosY) return A.NodePosY < B.NodePosY;
						return A.NodePosX < B.NodePosX;
					});
					int32 BannerStackH = 0;
					for (UEdGraphNode_Comment* Banner : EmptyBannerComments)
					{
						BannerStackH += FMath::Max(90, Banner->NodeHeight) + 40;
					}
					TopYOffset = 50 + BannerStackH;
				}
			}

			if (GLayoutBatchCapture && LayoutNodes.Num()>1)
			{
				FPureLayoutInput BatchItem;
				BatchItem.Nodes = std::move(Nodes);
				BatchItem.Edges = std::move(Edges);
				BatchItem.Horizontal = static_cast<double>(HSpacing);
				BatchItem.Vertical = static_cast<double>(VSpacing);
				BatchItem.bUseWrapped = bWantWrap;
				BatchItem.WrapCfg = WrapCfg;
				BatchItem.ExplicitRegions = std::move(ExplicitRegions);
				BatchItem.TopYOffset = TopYOffset;
				GLayoutBatchCapture->Inputs.push_back(std::move(BatchItem));
				GLayoutBatchCapture->GraphPaths.Add(Graph->GetPathName());
			}
			else if (bWantWrap)
			{
				const auto Wrapped = MonolithDataflowLayout::ArrangeWrapped(Nodes, Edges, ExplicitRegions, WrapCfg);
				MaxLayer = 0;
				for (int L : Wrapped.Layers) MaxLayer = FMath::Max(MaxLayer, L);
				Layers.SetNum(MaxLayer + 1);
				for (TArray<int32>& Layer : Layers) Layer.Reset();
				for (int32 I = 0; I < LayoutNodes.Num(); ++I)
				{
					LayoutNodes[I].FinalX = FMath::RoundToInt(Wrapped.Positions[I].X) + 50;
					LayoutNodes[I].FinalY = FMath::RoundToInt(Wrapped.Positions[I].Y) + TopYOffset;
					LayoutNodes[I].Layer = Wrapped.Layers[I];
					Layers[Wrapped.Layers[I]].Add(I);
				}
				bDidWrap = Wrapped.bWrapped;
				WrappedRowCount = Wrapped.RowCount;
				WrappedRegionCount = static_cast<int32>(Wrapped.Regions.size());
				WrappedRegionBoxes = Wrapped.Regions;
			}
			else
			{
				const auto Arranged = MonolithDataflowLayout::Arrange(Nodes, Edges, HSpacing, VSpacing);
				MaxLayer = *std::max_element(Arranged.Layers.begin(), Arranged.Layers.end());
				Layers.SetNum(MaxLayer+1);
				for (TArray<int32>& Layer : Layers) Layer.Reset();
				for (int32 I=0; I<LayoutNodes.Num(); ++I)
				{
					LayoutNodes[I].FinalX = FMath::RoundToInt(Arranged.Positions[I].X);
					LayoutNodes[I].FinalY = FMath::RoundToInt(Arranged.Positions[I].Y);
					LayoutNodes[I].Layer = Arranged.Layers[I];
					Layers[Arranged.Layers[I]].Add(I);
				}
			}
		}

		if (!bWantWrap)
		{
			// Translate so min position = (50, TopYOffset)
			int32 MinX = INT32_MAX, MinY = INT32_MAX;
			for (const FLayoutNode& LN : LayoutNodes)
			{
				MinX = FMath::Min(MinX, LN.FinalX);
				MinY = FMath::Min(MinY, LN.FinalY);
			}

			int32 OffsetX = 50 - MinX;
			int32 OffsetY = TopYOffset - MinY;
			for (FLayoutNode& LN : LayoutNodes)
			{
				LN.FinalX += OffsetX;
				LN.FinalY += OffsetY;
			}
		}
	}

	// ========================================================================
	//  PHASE 5: POST-PROCESSING — Apply positions, resize comments
	// ========================================================================


	TArray<FString> ProposedOverlaps;
	for (int32 I = 0; I < LayoutNodes.Num(); ++I)
	{
		const FLayoutNode& A = LayoutNodes[I];
		const int32 AX = A.bPinned ? A.OrigX : A.FinalX;
		const int32 AY = A.bPinned ? A.OrigY : A.FinalY;
		for (int32 J = I + 1; J < LayoutNodes.Num(); ++J)
		{
			const FLayoutNode& B = LayoutNodes[J];
			const int32 BX = B.bPinned ? B.OrigX : B.FinalX;
			const int32 BY = B.bPinned ? B.OrigY : B.FinalY;
			const bool bOverlaps = AX < BX + FMath::CeilToInt(B.EstWidth)
				&& BX < AX + FMath::CeilToInt(A.EstWidth)
				&& AY < BY + FMath::CeilToInt(B.EstHeight)
				&& BY < AY + FMath::CeilToInt(A.EstHeight);
			if (bOverlaps)
			{
				ProposedOverlaps.Add(FString::Printf(TEXT("%s <-> %s"),
					*A.GraphNode->GetName(), *B.GraphNode->GetName()));
			}
		}
	}
	if (!ProposedOverlaps.IsEmpty())
	{
		return FMonolithActionResult::Error(FString::Printf(
			TEXT("Layout produced %d overlapping node rectangle(s); first: %s. No coordinates changed."),
			ProposedOverlaps.Num(), *ProposedOverlaps[0]));
	}

	int32 ProposedMoveCount = 0;
	TArray<TSharedPtr<FJsonValue>> ProposedPositions;
	for (const FLayoutNode& LN : LayoutNodes)
	{
		auto P = MakeShared<FJsonObject>();
		P->SetStringField(TEXT("node_id"), LN.GraphNode->NodeGuid.ToString());
		P->SetStringField(TEXT("node_name"), LN.GraphNode->GetName());
		P->SetNumberField(TEXT("x"), LN.bPinned ? LN.OrigX : LN.FinalX);
		P->SetNumberField(TEXT("y"), LN.bPinned ? LN.OrigY : LN.FinalY);
		ProposedPositions.Add(MakeShared<FJsonValueObject>(P));
		if (!LN.bPinned && (LN.OrigX != LN.FinalX || LN.OrigY != LN.FinalY)) ++ProposedMoveCount;
	}
	int32 BackEdgeCount = 0;
	for (const FLayoutEdge& E : LayoutEdges)
	{
		if (E.bReversed) BackEdgeCount++;
	}
	const bool bIsRigVMGraph = (Cast<URigVMEdGraph>(Graph) != nullptr);
	const FString OptimizerName = (!bStateMachineLayout && LayoutMode == TEXT("all"))
		? (bDidWrap ? TEXT("global_pins_routes_v2_wrapped") : TEXT("global_pins_routes_v2"))
		: TEXT("existing_strategy");

	// Compute proposed region and banner rectangles once so dry_run and apply report identical geometry.
	int32 Row0MaxRight = 0;
	int32 AllMaxRight = 0;
	for (const FLayoutNode& LN : LayoutNodes)
	{
		const int32 NX = LN.bPinned ? LN.OrigX : LN.FinalX;
		AllMaxRight = FMath::Max(AllMaxRight, NX + FMath::CeilToInt(LN.EstWidth));
	}
	TArray<TSharedPtr<FJsonValue>> RegionsLayoutJson;
	for (size_t RIdx = 0; RIdx < WrappedRegionBoxes.size(); ++RIdx)
	{
		const auto& RB = WrappedRegionBoxes[RIdx];
		int32 RMinX = INT32_MAX, RMinY = INT32_MAX, RMaxX = INT32_MIN, RMaxY = INT32_MIN;
		for (int NI : RB.NodeIndices)
		{
			const FLayoutNode& LN = LayoutNodes[NI];
			const int32 NX = LN.bPinned ? LN.OrigX : LN.FinalX;
			const int32 NY = LN.bPinned ? LN.OrigY : LN.FinalY;
			RMinX = FMath::Min(RMinX, NX);
			RMinY = FMath::Min(RMinY, NY);
			RMaxX = FMath::Max(RMaxX, NX + FMath::CeilToInt(LN.EstWidth));
			RMaxY = FMath::Max(RMaxY, NY + FMath::CeilToInt(LN.EstHeight));
		}
		const int32 Pad = 44;
		FString RegTitle;
		int32 RegFontSize = 18;
		if (bHasExplicitRegions && static_cast<int32>(RIdx) < ParsedRegions.Num())
		{
			RegTitle = ParsedRegions[static_cast<int32>(RIdx)].Title;
			RegFontSize = ParsedRegions[static_cast<int32>(RIdx)].FontSize;
		}
		const int32 HeaderH = RegTitle.IsEmpty() ? 72 : EstimateCommentHeaderHeight(RegTitle, RegFontSize);
		const int32 BoxX = (RMinX != INT32_MAX) ? (RMinX - Pad) : (FMath::RoundToInt(RB.X) + 50);
		const int32 BoxY = (RMinY != INT32_MAX) ? (RMinY - HeaderH) : (FMath::RoundToInt(RB.Y) + TopYOffset);
		const int32 BoxW = (RMinX != INT32_MAX) ? ((RMaxX - RMinX) + Pad * 2) : FMath::CeilToInt(RB.Width);
		const int32 BoxH = (RMinY != INT32_MAX) ? ((RMaxY - RMinY) + HeaderH + Pad) : FMath::CeilToInt(RB.Height);
		if (RB.Row == 0)
		{
			Row0MaxRight = FMath::Max(Row0MaxRight, BoxX + BoxW);
		}
		auto RObj = MakeShared<FJsonObject>();
		RObj->SetNumberField(TEXT("region_index"), RB.RegionIndex);
		RObj->SetNumberField(TEXT("row"), RB.Row);
		RObj->SetNumberField(TEXT("x"), BoxX);
		RObj->SetNumberField(TEXT("y"), BoxY);
		RObj->SetNumberField(TEXT("width"), BoxW);
		RObj->SetNumberField(TEXT("height"), BoxH);
		RObj->SetNumberField(TEXT("node_count"), static_cast<int32>(RB.NodeIndices.size()));
		if (!RegTitle.IsEmpty()) RObj->SetStringField(TEXT("title"), RegTitle);
		RegionsLayoutJson.Add(MakeShared<FJsonValueObject>(RObj));
	}

	const int32 BannerWidth = FMath::Max(600, (Row0MaxRight > 50) ? (Row0MaxRight - 50) : (AllMaxRight - 50 + 44));
	TSharedPtr<FJsonObject> BannerLayoutJson;
	if (BannerSpec.bPresent)
	{
		BannerLayoutJson = MakeShared<FJsonObject>();
		BannerLayoutJson->SetNumberField(TEXT("x"), 50);
		BannerLayoutJson->SetNumberField(TEXT("y"), 50);
		BannerLayoutJson->SetNumberField(TEXT("width"), BannerWidth);
		BannerLayoutJson->SetNumberField(TEXT("height"), ComputedBannerHeight);
		BannerLayoutJson->SetStringField(TEXT("title"), BannerSpec.Title);
	}

	// Plan 4-point pin-aligned corridor reroutes for cross-row wires when route_cross_row_wires=true.
	TArray<FCorridorRouteSpec> PlannedCorridorRoutes;
	TArray<TSharedPtr<FJsonValue>> CrossRowRoutesJson;
	if (bRouteCrossRowWires && bDidWrap && WrappedRowCount >= 2 && !WrappedRegionBoxes.empty())
	{
		struct FRegBounds { int32 Row = 0; int32 Left = 0; int32 Top = 0; int32 Right = 0; int32 Bottom = 0; };
		TArray<FRegBounds> RegBounds;
		RegBounds.SetNum(static_cast<int32>(WrappedRegionBoxes.size()));
		TMap<int32, int32> NodeToReg;
		TArray<int32> RowTopY, RowBottomY;
		RowTopY.Init(INT32_MAX, WrappedRowCount);
		RowBottomY.Init(INT32_MIN, WrappedRowCount);

		for (size_t RIdx = 0; RIdx < WrappedRegionBoxes.size(); ++RIdx)
		{
			const auto& RB = WrappedRegionBoxes[RIdx];
			const TSharedPtr<FJsonObject> RObj = RegionsLayoutJson[static_cast<int32>(RIdx)]->AsObject();
			const int32 BX = RObj->GetIntegerField(TEXT("x"));
			const int32 BY = RObj->GetIntegerField(TEXT("y"));
			const int32 BW = RObj->GetIntegerField(TEXT("width"));
			const int32 BH = RObj->GetIntegerField(TEXT("height"));
			FRegBounds& B = RegBounds[static_cast<int32>(RIdx)];
			B.Row = RB.Row; B.Left = BX; B.Top = BY; B.Right = BX + BW; B.Bottom = BY + BH;
			if (RB.Row >= 0 && RB.Row < WrappedRowCount)
			{
				RowTopY[RB.Row] = FMath::Min(RowTopY[RB.Row], BY);
				RowBottomY[RB.Row] = FMath::Max(RowBottomY[RB.Row], BY + BH);
			}
			for (int NI : RB.NodeIndices) NodeToReg.Add(NI, static_cast<int32>(RIdx));
		}

		struct FCrossEdgeCand
		{
			int32 SrcNode = -1;
			int32 DstNode = -1;
			int32 SrcReg = -1;
			int32 DstReg = -1;
			int32 SrcRow = 0;
			int32 DstRow = 0;
			int32 GapIdx = 0;
			bool bExec = false;
			double SrcPinY = 0.0;
			double DstPinY = 0.0;
			const UEdGraphPin* SrcPin = nullptr;
			const UEdGraphPin* DstPin = nullptr;
			FString SrcModelPinPath;
			FString DstModelPinPath;
			FString SrcName;
			FString DstName;
		};
		TArray<FCrossEdgeCand> Cands;
		TSet<TPair<const UEdGraphPin*, const UEdGraphPin*>> SeenPins;
		for (const FLayoutEdge& E : LayoutEdges)
		{
			if (!E.FromPin || !E.ToPin) continue;
			const int32* SReg = NodeToReg.Find(E.FromNode);
			const int32* DReg = NodeToReg.Find(E.ToNode);
			if (!SReg || !DReg) continue;
			const int32 SRow = RegBounds[*SReg].Row;
			const int32 DRow = RegBounds[*DReg].Row;
			if (SRow == DRow) continue;
			const TPair<const UEdGraphPin*, const UEdGraphPin*> Key(E.FromPin, E.ToPin);
			if (SeenPins.Contains(Key)) continue;
			SeenPins.Add(Key);

			FCrossEdgeCand C;
			C.SrcNode = E.FromNode;
			C.DstNode = E.ToNode;
			C.SrcReg = *SReg;
			C.DstReg = *DReg;
			C.SrcRow = SRow;
			C.DstRow = DRow;
			C.GapIdx = (SRow < DRow) ? SRow : (SRow - 1);
			C.bExec = IsExecPin(E.FromPin);
			C.SrcPin = E.FromPin;
			C.DstPin = E.ToPin;
			const FLayoutNode& SLN = LayoutNodes[E.FromNode];
			const FLayoutNode& DLN = LayoutNodes[E.ToNode];
			const int32 SY = SLN.bPinned ? SLN.OrigY : SLN.FinalY;
			const int32 DY = DLN.bPinned ? DLN.OrigY : DLN.FinalY;
			const FVector2D* SOff = PinOffsets.Find(E.FromPin);
			const FVector2D* DOff = PinOffsets.Find(E.ToPin);
			C.SrcPinY = static_cast<double>(SY) + (SOff ? SOff->Y : static_cast<double>(SLN.EstHeight) * 0.5);
			C.DstPinY = static_cast<double>(DY) + (DOff ? DOff->Y : static_cast<double>(DLN.EstHeight) * 0.5);
			C.SrcName = SLN.GraphNode->GetName();
			C.DstName = DLN.GraphNode->GetName();

			if (bIsRigVMGraph)
			{
				const URigVMEdGraphNode* SRig = Cast<URigVMEdGraphNode>(SLN.GraphNode);
				const URigVMEdGraphNode* DRig = Cast<URigVMEdGraphNode>(DLN.GraphNode);
				if (SRig && DRig)
				{
					const URigVMPin* SMP = SRig->FindModelPinFromGraphPin(E.FromPin);
					const URigVMPin* DMP = DRig->FindModelPinFromGraphPin(E.ToPin);
					if (SMP && DMP)
					{
						C.SrcModelPinPath = SMP->GetPinPath();
						C.DstModelPinPath = DMP->GetPinPath();
					}
				}
			}
			Cands.Add(MoveTemp(C));
		}

		Cands.Sort([](const FCrossEdgeCand& A, const FCrossEdgeCand& B)
		{
			if (A.GapIdx != B.GapIdx) return A.GapIdx < B.GapIdx;
			if (A.bExec != B.bExec) return A.bExec;
			if (A.SrcRow != B.SrcRow) return A.SrcRow < B.SrcRow;
			if (A.DstRow != B.DstRow) return A.DstRow < B.DstRow;
			if (!FMath::IsNearlyEqual(A.SrcPinY, B.SrcPinY)) return A.SrcPinY < B.SrcPinY;
			if (A.SrcName != B.SrcName) return A.SrcName < B.SrcName;
			return A.DstName < B.DstName;
		});

		TMap<int32, TArray<int32>> GapBuckets;
		for (int32 CI = 0; CI < Cands.Num(); ++CI)
		{
			GapBuckets.FindOrAdd(Cands[CI].GapIdx).Add(CI);
		}
		TMap<int32, int32> RegExitCount, RegEntryCount;
		const double PinOffX = bIsRigVMGraph ? 21.0 : 12.0;
		const double PinOffY = bIsRigVMGraph ? 9.5 : 12.0;

		for (int32 GapIdx = 0; GapIdx < WrappedRowCount - 1; ++GapIdx)
		{
			const TArray<int32>* Bucket = GapBuckets.Find(GapIdx);
			if (!Bucket || Bucket->IsEmpty()) continue;
			const double GutterTop = static_cast<double>(RowBottomY[GapIdx]);
			const double GutterBottom = static_cast<double>(RowTopY[GapIdx + 1]);
			const double SpanH = FMath::Max(40.0, GutterBottom - GutterTop);
			const double Margin = FMath::Min(24.0, SpanH * 0.2);
			const double UsableH = FMath::Max(0.0, SpanH - 2.0 * Margin);
			const int32 N = Bucket->Num();
			const double LaneStep = (N > 1) ? FMath::Min(24.0, UsableH / static_cast<double>(N - 1)) : 0.0;
			const double CenterY = (GutterTop + GutterBottom) * 0.5;

			for (int32 K = 0; K < N; ++K)
			{
				const FCrossEdgeCand& C = Cands[(*Bucket)[K]];
				const double GutterY = CenterY + (static_cast<double>(K) - static_cast<double>(N - 1) * 0.5) * LaneStep;
				const int32 ExitIdx = RegExitCount.FindOrAdd(C.SrcReg)++;
				const int32 EntryIdx = RegEntryCount.FindOrAdd(C.DstReg)++;
				const double ExitX = static_cast<double>(RegBounds[C.SrcReg].Right) + 48.0 + 24.0 * ExitIdx;
				const double EntryX = static_cast<double>(RegBounds[C.DstReg].Left) - 48.0 - 24.0 * EntryIdx;

				FCorridorRouteSpec Spec;
				Spec.RouteKey = FString::Printf(TEXT("%sR%dto%d_%d"), CorridorReroutePrefix, C.SrcRow, C.DstRow, K);
				Spec.SrcEdPin = const_cast<UEdGraphPin*>(C.SrcPin);
				Spec.DstEdPin = const_cast<UEdGraphPin*>(C.DstPin);
				Spec.SrcModelPinPath = C.SrcModelPinPath;
				Spec.DstModelPinPath = C.DstModelPinPath;
				Spec.SrcNodeName = C.SrcName;
				Spec.DstNodeName = C.DstName;
				Spec.SrcRow = C.SrcRow;
				Spec.DstRow = C.DstRow;
				Spec.bIsExec = C.bExec;

				if (FMath::Abs(C.SrcPinY - GutterY) >= 20.0)
				{
					Spec.Waypoints.Add(FVector2D(FMath::RoundToDouble(ExitX - PinOffX), FMath::RoundToDouble(C.SrcPinY - PinOffY)));
				}
				Spec.Waypoints.Add(FVector2D(FMath::RoundToDouble(ExitX - PinOffX), FMath::RoundToDouble(GutterY - PinOffY)));
				Spec.Waypoints.Add(FVector2D(FMath::RoundToDouble(EntryX - PinOffX), FMath::RoundToDouble(GutterY - PinOffY)));
				if (FMath::Abs(C.DstPinY - GutterY) >= 20.0)
				{
					Spec.Waypoints.Add(FVector2D(FMath::RoundToDouble(EntryX - PinOffX), FMath::RoundToDouble(C.DstPinY - PinOffY)));
				}

				auto RouteObj = MakeShared<FJsonObject>();
				RouteObj->SetStringField(TEXT("src_node"), Spec.SrcNodeName);
				RouteObj->SetStringField(TEXT("dst_node"), Spec.DstNodeName);
				RouteObj->SetNumberField(TEXT("src_row"), Spec.SrcRow);
				RouteObj->SetNumberField(TEXT("dst_row"), Spec.DstRow);
				RouteObj->SetBoolField(TEXT("is_exec"), Spec.bIsExec);
				TArray<TSharedPtr<FJsonValue>> WPs;
				for (const FVector2D& WP : Spec.Waypoints)
				{
					TArray<TSharedPtr<FJsonValue>> Pt = {
						MakeShared<FJsonValueNumber>(WP.X),
						MakeShared<FJsonValueNumber>(WP.Y)
					};
					WPs.Add(MakeShared<FJsonValueArray>(Pt));
				}
				RouteObj->SetArrayField(TEXT("waypoints"), WPs);
				CrossRowRoutesJson.Add(MakeShared<FJsonValueObject>(RouteObj));
				PlannedCorridorRoutes.Add(MoveTemp(Spec));
			}
		}
	}

	if (bDryRun)
	{
		auto R = MakeShared<FJsonObject>();
		R->SetBoolField(TEXT("dry_run"), true);
		R->SetStringField(TEXT("graph_path"), Graph->GetPathName());
		R->SetNumberField(TEXT("layers"), MaxLayer + 1);
		R->SetArrayField(TEXT("positions"), ProposedPositions);
		R->SetArrayField(TEXT("node_sizes"), NodeSizes);
		R->SetStringField(TEXT("size_source"), SizeSource);
		R->SetStringField(TEXT("asset_path"), AssetPath);
		R->SetStringField(TEXT("graph_name"), GraphName);
		R->SetNumberField(TEXT("nodes_repositioned"), ProposedMoveCount);
		R->SetNumberField(TEXT("total_nodes"), LayoutNodes.Num());
		R->SetNumberField(TEXT("total_edges"), LayoutEdges.Num());
		R->SetStringField(TEXT("layout_mode"), LayoutMode);
		R->SetStringField(TEXT("formatter_used"), TEXT("monolith"));
		R->SetStringField(TEXT("layout_strategy"), bStateMachineLayout ? TEXT("state_machine") : TEXT("sugiyama"));
		R->SetStringField(TEXT("dataflow_optimizer"), OptimizerName);
		R->SetNumberField(TEXT("horizontal_spacing"), HSpacing);
		R->SetNumberField(TEXT("vertical_spacing"), VSpacing);
		R->SetNumberField(TEXT("max_width"), MaxWidth);
		R->SetStringField(TEXT("wrap_mode"), WrapMode);
		R->SetBoolField(TEXT("wrapped"), bDidWrap);
		R->SetNumberField(TEXT("wrapped_rows"), WrappedRowCount);
		R->SetNumberField(TEXT("wrapped_regions"), WrappedRegionCount);
		if (!RegionsLayoutJson.IsEmpty()) R->SetArrayField(TEXT("regions_layout"), RegionsLayoutJson);
		if (BannerLayoutJson.IsValid()) R->SetObjectField(TEXT("banner_layout"), BannerLayoutJson);
		if (!CrossRowRoutesJson.IsEmpty()) R->SetArrayField(TEXT("cross_row_routes"), CrossRowRoutesJson);
		R->SetBoolField(TEXT("rigvm_graph"), bIsRigVMGraph);
		R->SetNumberField(TEXT("overlap_count"), 0);
		R->SetNumberField(TEXT("cycles_broken"), BackEdgeCount);
		return FMonolithActionResult::Success(R);
	}

	FScopedTransaction Transaction(NSLOCTEXT("Monolith", "AutoLayoutGraph", "Monolith: arrange graph"));
	BP->Modify();
	int32 NodesPinned = 0;
	TMap<FString, FIntPoint> NodePosTargets;
	for (const FLayoutNode& LN : LayoutNodes)
	{
		if (LN.bPinned)
		{
			NodesPinned++;
			continue;
		}
		NodePosTargets.Add(LN.GraphNode->GetName(), FIntPoint(LN.FinalX, LN.FinalY));
	}

	// Build comment removal, update, and creation targets.
	TMap<FString, FCommentRectTarget> CommentTargets;
	TArray<FString> CommentsToRemove;
	TArray<FNewCommentSpec> CommentsToCreate;

	if (bReplaceExistingComments)
	{
		TSet<FString> ReferencedComments;
		if (BannerSpec.bPresent && !BannerSpec.CommentNodeName.IsEmpty())
		{
			ReferencedComments.Add(BannerSpec.CommentNodeName);
		}
		for (const FExplicitRegionSpec& Spec : ParsedRegions)
		{
			if (!Spec.CommentNodeName.IsEmpty()) ReferencedComments.Add(Spec.CommentNodeName);
		}
		for (UEdGraphNode_Comment* Comment : CommentNodes)
		{
			if (Comment && !ReferencedComments.Contains(Comment->GetName()))
			{
				CommentsToRemove.Add(Comment->GetName());
			}
		}
	}

	if (BannerSpec.bPresent)
	{
		if (!BannerSpec.CommentNodeName.IsEmpty())
		{
			FCommentRectTarget BT;
			BT.X = 50;
			BT.Y = 50;
			BT.Width = BannerWidth;
			BT.Height = ComputedBannerHeight;
			BT.bUpdateText = !BannerSpec.Title.IsEmpty();
			BT.Title = BannerSpec.Title;
			BT.bUpdateColor = BannerSpec.bHasColor;
			BT.Color = BannerSpec.Color;
			BT.FontSize = BannerSpec.FontSize;
			CommentTargets.Add(BannerSpec.CommentNodeName, MoveTemp(BT));
		}
		else
		{
			FNewCommentSpec NewBanner;
			NewBanner.DesiredName = TEXT("Comment_OverviewBanner");
			NewBanner.Title = BannerSpec.Title;
			NewBanner.X = 50;
			NewBanner.Y = 50;
			NewBanner.Width = BannerWidth;
			NewBanner.Height = ComputedBannerHeight;
			NewBanner.Color = BannerSpec.Color;
			NewBanner.FontSize = BannerSpec.FontSize;
			CommentsToCreate.Add(MoveTemp(NewBanner));
		}
	}

	if (bHasExplicitRegions)
	{
		for (int32 RIdx = 0; RIdx < ParsedRegions.Num(); ++RIdx)
		{
			const FExplicitRegionSpec& Spec = ParsedRegions[RIdx];
			if (Spec.Title.IsEmpty() && Spec.CommentNodeName.IsEmpty()) continue;
			int32 MinX = INT32_MAX, MinY = INT32_MAX;
			int32 MaxX = INT32_MIN, MaxY = INT32_MIN;
			for (int32 NI : Spec.NodeIndices)
			{
				const FLayoutNode& LN = LayoutNodes[NI];
				const int32 NX = LN.bPinned ? LN.OrigX : LN.FinalX;
				const int32 NY = LN.bPinned ? LN.OrigY : LN.FinalY;
				MinX = FMath::Min(MinX, NX);
				MinY = FMath::Min(MinY, NY);
				MaxX = FMath::Max(MaxX, NX + FMath::CeilToInt(LN.EstWidth));
				MaxY = FMath::Max(MaxY, NY + FMath::CeilToInt(LN.EstHeight));
			}
			if (MinX == INT32_MAX) continue;
			const int32 Padding = 44;
			const int32 Header = EstimateCommentHeaderHeight(Spec.Title, Spec.FontSize);
			const int32 BX = MinX - Padding;
			const int32 BY = MinY - Header;
			const int32 BW = (MaxX - MinX) + Padding * 2;
			const int32 BH = (MaxY - MinY) + Header + Padding;

			if (!Spec.CommentNodeName.IsEmpty())
			{
				FCommentRectTarget CT;
				CT.X = BX; CT.Y = BY; CT.Width = BW; CT.Height = BH;
				CT.bUpdateText = !Spec.Title.IsEmpty();
				CT.Title = Spec.Title;
				CT.bUpdateColor = Spec.bHasColor;
				CT.Color = Spec.Color;
				CT.FontSize = Spec.FontSize;
				CommentTargets.Add(Spec.CommentNodeName, MoveTemp(CT));
			}
			else
			{
				FNewCommentSpec NewC;
				NewC.DesiredName = FString::Printf(TEXT("Comment_Region_%d"), RIdx + 1);
				NewC.Title = Spec.Title;
				NewC.X = BX; NewC.Y = BY; NewC.Width = BW; NewC.Height = BH;
				NewC.Color = Spec.Color;
				NewC.FontSize = Spec.FontSize;
				CommentsToCreate.Add(MoveTemp(NewC));
			}
		}
	}
	else if (!bReplaceExistingComments)
	{
		// Resize existing comment nodes to encompass their contained nodes (and position empty overview banners above Row 1).
		int32 BannerCursorY = 50;
		for (UEdGraphNode_Comment* Comment : CommentNodes)
		{
			if (!Comment) continue;
			if (BannerSpec.bPresent && Comment->GetName() == BannerSpec.CommentNodeName) continue;

			if (EmptyBannerComments.Contains(Comment))
			{
				const int32 BH = FMath::Max(90, Comment->NodeHeight);
				const int32 BW = FMath::Max(600, Comment->NodeWidth);
				CommentTargets.Add(Comment->GetName(), {50, BannerCursorY, BW, BH});
				BannerCursorY += BH + 40;
				continue;
			}

			int32 MinX = INT32_MAX, MinY = INT32_MAX;
			int32 MaxX = INT32_MIN, MaxY = INT32_MIN;
			int32 ContainedCount = 0;

			if (const TArray<int32>* RegionMembers = CommentToRegionNodes.Find(Comment))
			{
				for (int32 NI : *RegionMembers)
				{
					const FLayoutNode& LN = LayoutNodes[NI];
					const int32 NX = LN.bPinned ? LN.OrigX : LN.FinalX;
					const int32 NY = LN.bPinned ? LN.OrigY : LN.FinalY;
					MinX = FMath::Min(MinX, NX);
					MinY = FMath::Min(MinY, NY);
					MaxX = FMath::Max(MaxX, NX + FMath::CeilToInt(LN.EstWidth));
					MaxY = FMath::Max(MaxY, NY + FMath::CeilToInt(LN.EstHeight));
					ContainedCount++;
				}
			}
			else
			{
				const int32 CX = Comment->NodePosX;
				const int32 CY = Comment->NodePosY;
				const int32 CW = Comment->NodeWidth;
				const int32 CH = Comment->NodeHeight;
				for (const FLayoutNode& LN : LayoutNodes)
				{
					if (LN.OrigX >= CX && LN.OrigX <= CX + CW &&
						LN.OrigY >= CY && LN.OrigY <= CY + CH)
					{
						const int32 NX = LN.bPinned ? LN.OrigX : LN.FinalX;
						const int32 NY = LN.bPinned ? LN.OrigY : LN.FinalY;
						MinX = FMath::Min(MinX, NX);
						MinY = FMath::Min(MinY, NY);
						MaxX = FMath::Max(MaxX, NX + FMath::CeilToInt(LN.EstWidth));
						MaxY = FMath::Max(MaxY, NY + FMath::CeilToInt(LN.EstHeight));
						ContainedCount++;
					}
				}
			}

			if (ContainedCount > 0)
			{
				const int32 Padding = 44;
				const int32 Header = EstimateCommentHeaderHeight(Comment->NodeComment, Comment->FontSize);
				CommentTargets.Add(Comment->GetName(), {
					MinX - Padding,
					MinY - Header,
					(MaxX - MinX) + Padding * 2,
					(MaxY - MinY) + Header + Padding
				});
			}
		}
	}

	bool bRigVMSynced = false;
	int32 CommentsCreated = 0;
	int32 CommentsRemoved = 0;
	int32 ReroutesCreated = 0;
	int32 ReroutesRemoved = 0;
	const int32 NodesRepositioned = ApplyGraphLayoutToAsset(
		BP, Graph, NodePosTargets, CommentTargets, bRigVMSynced,
		CommentsToRemove, CommentsToCreate, &CommentsCreated, &CommentsRemoved,
		bRouteCrossRowWires, PlannedCorridorRoutes, &ReroutesCreated, &ReroutesRemoved);
	if (!bRigVMSynced)
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(BP);
	}

	// --- Build result ---
	auto ResultJson = MakeShared<FJsonObject>();
	ResultJson->SetBoolField(TEXT("dry_run"), false);
	ResultJson->SetStringField(TEXT("graph_path"), Graph->GetPathName());
	ResultJson->SetArrayField(TEXT("positions"), ProposedPositions);
	ResultJson->SetArrayField(TEXT("node_sizes"), NodeSizes);
	ResultJson->SetStringField(TEXT("size_source"), SizeSource);
	ResultJson->SetStringField(TEXT("asset_path"), AssetPath);
	ResultJson->SetStringField(TEXT("graph_name"), GraphName);
	ResultJson->SetNumberField(TEXT("nodes_repositioned"), NodesRepositioned);
	// Explicit, because "0 repositioned" and "everything was already where the
	// caller put it" read identically otherwise -- the failure new_only used to
	// hide behind.
	ResultJson->SetNumberField(TEXT("nodes_pinned"), NodesPinned);
	ResultJson->SetNumberField(TEXT("total_nodes"), LayoutNodes.Num());
	ResultJson->SetNumberField(TEXT("total_edges"), LayoutEdges.Num());
	ResultJson->SetNumberField(TEXT("layers"), MaxLayer + 1);
	ResultJson->SetStringField(TEXT("layout_mode"), LayoutMode);
	ResultJson->SetStringField(TEXT("formatter_used"), TEXT("monolith"));
	ResultJson->SetStringField(TEXT("layout_strategy"), bStateMachineLayout ? TEXT("state_machine") : TEXT("sugiyama"));
	ResultJson->SetStringField(TEXT("dataflow_optimizer"), OptimizerName);
	ResultJson->SetNumberField(TEXT("horizontal_spacing"), HSpacing);
	ResultJson->SetNumberField(TEXT("vertical_spacing"), VSpacing);
	ResultJson->SetNumberField(TEXT("max_width"), MaxWidth);
	ResultJson->SetStringField(TEXT("wrap_mode"), WrapMode);
	ResultJson->SetBoolField(TEXT("wrapped"), bDidWrap);
	ResultJson->SetNumberField(TEXT("wrapped_rows"), WrappedRowCount);
	ResultJson->SetNumberField(TEXT("wrapped_regions"), WrappedRegionCount);
	if (!RegionsLayoutJson.IsEmpty()) ResultJson->SetArrayField(TEXT("regions_layout"), RegionsLayoutJson);
	if (BannerLayoutJson.IsValid()) ResultJson->SetObjectField(TEXT("banner_layout"), BannerLayoutJson);
	if (!CrossRowRoutesJson.IsEmpty()) ResultJson->SetArrayField(TEXT("cross_row_routes"), CrossRowRoutesJson);
	if (CommentsCreated > 0) ResultJson->SetNumberField(TEXT("comments_created"), CommentsCreated);
	if (CommentsRemoved > 0) ResultJson->SetNumberField(TEXT("comments_removed"), CommentsRemoved);
	if (bRouteCrossRowWires || ReroutesCreated > 0 || ReroutesRemoved > 0)
	{
		ResultJson->SetNumberField(TEXT("reroutes_created"), ReroutesCreated);
		ResultJson->SetNumberField(TEXT("reroutes_removed"), ReroutesRemoved);
	}
	ResultJson->SetBoolField(TEXT("rigvm_graph"), bIsRigVMGraph);
	ResultJson->SetBoolField(TEXT("rigvm_synced"), bRigVMSynced);

	// Include per-layer node counts
	TArray<TSharedPtr<FJsonValue>> LayerInfo;
	for (int32 i = 0; i <= MaxLayer; i++)
	{
		auto LObj = MakeShared<FJsonObject>();
		LObj->SetNumberField(TEXT("layer"), i);
		LObj->SetNumberField(TEXT("node_count"), Layers[i].Num());
		LayerInfo.Add(MakeShared<FJsonValueObject>(LObj));
	}
	ResultJson->SetArrayField(TEXT("layer_info"), LayerInfo);

	ResultJson->SetNumberField(TEXT("cycles_broken"), BackEdgeCount);
	ResultJson->SetNumberField(TEXT("overlap_count"), 0);

	if (CommentNodes.Num() > 0)
	{
		ResultJson->SetNumberField(TEXT("comment_nodes"), CommentNodes.Num());
	}

	return FMonolithActionResult::Success(ResultJson);
}
