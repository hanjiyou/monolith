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
#include "Framework/Application/SlateApplication.h"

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
			.Optional(TEXT("dry_run"), TEXT("boolean"), TEXT("Return proposed coordinates without modifying assets; built-in formatter only"), TEXT("false"))
			.Optional(TEXT("size_source"), TEXT("string"), TEXT("estimated (headless) or widget (detached Slate graph at 1:1, no asset preview; fail if unavailable)"), TEXT("estimated"))
			.Optional(TEXT("horizontal_spacing"), TEXT("integer"), TEXT("Horizontal spacing between layers in pixels"), TEXT("350"))
			.Optional(TEXT("vertical_spacing"), TEXT("integer"), TEXT("Vertical spacing between nodes in pixels"), TEXT("80"))
			.Optional(TEXT("layout_mode"), TEXT("string"), TEXT("Layout mode: 'all' (default, lays out every node), 'new_only' (moves only nodes at 0,0 or piled on top of another node, leaving hand-placed nodes alone — note that add_node's cascading default placement lands nodes in clear space, so those are NOT candidates; use 'all' to fold new nodes into the flow), 'selected' (only node_ids)"), TEXT("all"))
			.Optional(TEXT("node_ids"), TEXT("array"), TEXT("Array of node IDs to layout (for 'selected' mode)"))
			.Optional(TEXT("formatter"), TEXT("string"), TEXT("Formatter: 'auto' (default, prefers Blueprint Assist if available), 'blueprint_assist' (BA only, fails if unavailable), or 'monolith' (built-in Sugiyama)"), TEXT("auto"))
			.Build());
}

// ============================================================================
//  Internal types and helpers
// ============================================================================

namespace
{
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
		return Pin && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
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
	if (HSpacing < 32 || VSpacing < 16)
		return FMonolithActionResult::Error(TEXT("Spacing must be at least 32 horizontal and 16 vertical."));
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
	if (bAllGraphs)
	{
		if (LayoutMode != TEXT("all") || Params->HasField(TEXT("graph_path")) || Params->HasField(TEXT("graph_name")))
			return FMonolithActionResult::Error(TEXT("all_graphs requires layout_mode=all and no graph selector."));
		// Validate every graph before applying any coordinates.
		for (int32 Pass = 0; Pass < (bDryRun ? 1 : 2); ++Pass)
		{
			TArray<TSharedPtr<FJsonValue>> Results;
			for (UEdGraph* G : Graphs)
			{
				auto Child = MakeShared<FJsonObject>();
				Child->Values = Params->Values;
				Child->SetBoolField(TEXT("all_graphs"), false);
				Child->SetBoolField(TEXT("dry_run"), Pass == 0);
				Child->SetStringField(TEXT("formatter"), TEXT("monolith"));
				Child->SetStringField(TEXT("graph_path"), G->GetPathName());
				FMonolithActionResult R = HandleAutoLayout(Child);
				if (!R.bSuccess) return R;
				Results.Add(MakeShared<FJsonValueObject>(R.Result));
			}
			if (bDryRun || Pass == 1)
			{
				auto R = MakeShared<FJsonObject>();
				R->SetArrayField(TEXT("graphs"), Results);
				R->SetBoolField(TEXT("dry_run"), bDryRun);
				R->SetNumberField(TEXT("graph_count"), Results.Num());
				return FMonolithActionResult::Success(R);
			}
		}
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

	// Build node array (only comments are excluded; reroutes preserve connectivity).
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (!Node) continue;

		ELayoutNodeKind Kind = ClassifyNode(Node);

		if (Kind == ELayoutNodeKind::Comment)
		{
			CommentNodes.Add(Cast<UEdGraphNode_Comment>(Node));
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
	// Measure actual UE node widgets, not NodeWidth (often zero for auto-sized nodes).
	// Prepass computes Slate desired sizes at graph scale 1.0, independent of screen DPI.
	if (SizeSource == TEXT("widget"))
	{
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
			int32 Weight = bExec ? 5 : 1;

			for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
			{
				if (!LinkedPin) continue;
				UEdGraphNode* TargetNode = LinkedPin->GetOwningNode();
				if (!TargetNode) continue;

				int32* TargetIdx = NodeToIndex.Find(TargetNode);
				if (!TargetIdx) continue; // Target is a comment or reroute

				// Avoid duplicate edges
				bool bDuplicate = false;
				for (int32 EI : LayoutNodes[NI].OutEdges)
				{
					if (LayoutEdges[EI].ToNode == *TargetIdx)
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

				LayoutNodes[NI].OutEdges.Add(EdgeIdx);
				LayoutNodes[*TargetIdx].InEdges.Add(EdgeIdx);
				LayoutEdges.Add(E);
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

		// Translate so min position = (50, 50)
		int32 MinX = INT32_MAX, MinY = INT32_MAX;
		for (const FLayoutNode& LN : LayoutNodes)
		{
			MinX = FMath::Min(MinX, LN.FinalX);
			MinY = FMath::Min(MinY, LN.FinalY);
		}

		int32 OffsetX = 50 - MinX;
		int32 OffsetY = 50 - MinY;
		for (FLayoutNode& LN : LayoutNodes)
		{
			LN.FinalX += OffsetX;
			LN.FinalY += OffsetY;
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
		R->SetNumberField(TEXT("horizontal_spacing"), HSpacing);
		R->SetNumberField(TEXT("vertical_spacing"), VSpacing);
		R->SetNumberField(TEXT("overlap_count"), 0);
		R->SetNumberField(TEXT("cycles_broken"), BackEdgeCount);
		return FMonolithActionResult::Success(R);
	}
	FScopedTransaction Transaction(NSLOCTEXT("Monolith", "AutoLayoutGraph", "Monolith: arrange graph"));
	BP->Modify();
	Graph->Modify();
	int32 NodesRepositioned = 0;
	int32 NodesPinned = 0;

	for (FLayoutNode& LN : LayoutNodes)
	{
		if (LN.bPinned)
		{
			NodesPinned++;
			continue;
		}

		if (LN.OrigX == LN.FinalX && LN.OrigY == LN.FinalY) continue;
		LN.GraphNode->Modify();
		LN.GraphNode->NodePosX = LN.FinalX;
		LN.GraphNode->NodePosY = LN.FinalY;
		NodesRepositioned++;
	}

	// Resize comment nodes to encompass their contained nodes
	// We use original (pre-layout) positions to determine which nodes were inside each comment,
	// then resize the comment to encompass those nodes at their new positions.
	for (UEdGraphNode_Comment* Comment : CommentNodes)
	{
		if (!Comment) continue;

		int32 CX = Comment->NodePosX;
		int32 CY = Comment->NodePosY;
		int32 CW = Comment->NodeWidth;
		int32 CH = Comment->NodeHeight;

		int32 MinX = INT32_MAX, MinY = INT32_MAX;
		int32 MaxX = INT32_MIN, MaxY = INT32_MIN;
		int32 ContainedCount = 0;

		for (const FLayoutNode& LN : LayoutNodes)
		{
			// Was this node originally inside the comment bounds?
			if (LN.OrigX >= CX && LN.OrigX <= CX + CW &&
				LN.OrigY >= CY && LN.OrigY <= CY + CH)
			{
				// Use the node's final position (after layout)
				int32 NX = LN.bPinned ? LN.GraphNode->NodePosX : LN.FinalX;
				int32 NY = LN.bPinned ? LN.GraphNode->NodePosY : LN.FinalY;

				MinX = FMath::Min(MinX, NX);
				MinY = FMath::Min(MinY, NY);
				MaxX = FMath::Max(MaxX, NX + (int32)LN.EstWidth);
				MaxY = FMath::Max(MaxY, NY + (int32)LN.EstHeight);
				ContainedCount++;
			}
		}

		if (ContainedCount > 0)
		{
			Comment->Modify();
			const int32 Padding = 40;
			Comment->NodePosX = MinX - Padding;
			Comment->NodePosY = MinY - Padding - 30; // Extra for comment title bar
			Comment->NodeWidth = (MaxX - MinX) + Padding * 2;
			Comment->NodeHeight = (MaxY - MinY) + Padding * 2 + 30;
		}
	}

	// Mark blueprint as modified
	Graph->NotifyGraphChanged();
	FBlueprintEditorUtils::MarkBlueprintAsModified(BP);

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
	ResultJson->SetNumberField(TEXT("horizontal_spacing"), HSpacing);
	ResultJson->SetNumberField(TEXT("vertical_spacing"), VSpacing);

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
