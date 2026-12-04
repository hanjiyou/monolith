#include "MonolithAnimCompiledMapping.h"
#include "MonolithAnimBindingTracker.h"

#include "MonolithAnimNodeBindingReader.h"
#include "MonolithAssetUtils.h"
#include "MonolithPropertyAccessReader.h"

#include "AnimGraphNode_Base.h"
#include "AnimGraphNode_StateMachineBase.h"
#include "AnimStateAliasNode.h"
#include "AnimStateConduitNode.h"
#include "AnimStateNode.h"
#include "AnimStateNodeBase.h"
#include "AnimStateTransitionNode.h"
#include "AnimationStateMachineGraph.h"

#include "Animation/AnimBlueprint.h"
#include "Animation/AnimBlueprintGeneratedClass.h"
#include "Animation/AnimClassInterface.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimNode_LinkedAnimGraph.h"
#include "Animation/AnimNode_LinkedAnimLayer.h"
#include "Animation/AnimNode_StateMachine.h"
#include "Animation/AnimNode_TransitionResult.h"
#include "Animation/AnimStateMachineTypes.h"
#include "Components/SkeletalMeshComponent.h"
#include "Curves/CurveFloat.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/World.h"
#include "UObject/UnrealType.h"

namespace MonolithAnimAdaptive
{
namespace
{
	FString FormatGuid(const FGuid& Guid)
	{
		return Guid.IsValid() ? Guid.ToString(EGuidFormats::DigitsWithHyphens) : FString();
	}

	uint32 FloatToBitsLocal(float Value)
	{
		uint32 Bits = 0;
		static_assert(sizeof(Bits) == sizeof(Value), "float must be 32 bits");
		FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
		return Bits;
	}

	FString BlendOptionToString(EAlphaBlendOption Mode)
	{
		if (const UEnum* Enum = StaticEnum<EAlphaBlendOption>())
		{
			return Enum->GetNameStringByValue(static_cast<int64>(Mode));
		}
		return FString::FromInt(static_cast<int32>(Mode));
	}

	FString LogicTypeToString(ETransitionLogicType::Type LogicType)
	{
		switch (LogicType)
		{
		case ETransitionLogicType::TLT_StandardBlend:   return TEXT("StandardBlend");
		case ETransitionLogicType::TLT_Inertialization: return TEXT("Inertialization");
		case ETransitionLogicType::TLT_Custom:          return TEXT("Custom");
		default:                                        return TEXT("Unknown");
		}
	}

	struct FCompiledPropertyLookup
	{
		const FStructProperty* Property = nullptr;
		int32 AllocatedNodeIndex = INDEX_NONE;
		int32 PropertyArrayPos = INDEX_NONE;
		FString PropertyName;
		FString StructPath;
	};

	bool ResolveAllocatedIndex(
		const TArray<FStructProperty*>& AnimNodeProperties,
		int32 AllocatedIndex,
		FCompiledPropertyLookup& OutLookup)
	{
		const int32 ArrayPos = AllocatedIndexToPropertyArrayPos(AllocatedIndex, AnimNodeProperties.Num());
		if (!AnimNodeProperties.IsValidIndex(ArrayPos))
		{
			return false;
		}
		const FStructProperty* Prop = AnimNodeProperties[ArrayPos];
		if (!Prop || !Prop->Struct)
		{
			return false;
		}
		OutLookup.Property = Prop;
		OutLookup.AllocatedNodeIndex = AllocatedIndex;
		OutLookup.PropertyArrayPos = ArrayPos;
		OutLookup.PropertyName = Prop->GetName();
		OutLookup.StructPath = Prop->Struct->GetPathName();
		return true;
	}

	void ComputeSourceFingerprints(
		UAnimBlueprint* AnimBlueprint,
		FString& OutTopologyFingerprint,
		FString& OutAuthoredParamsFingerprint)
	{
		if (!AnimBlueprint)
		{
			OutTopologyFingerprint.Reset();
			OutAuthoredParamsFingerprint.Reset();
			return;
		}

		TArray<UEdGraph*> RawGraphs;
		AnimBlueprint->GetAllGraphs(RawGraphs);

		TArray<UEdGraph*> UniqueGraphs;
		TSet<const UEdGraph*> SeenGraphs;
		for (UEdGraph* Graph : RawGraphs)
		{
			if (Graph && !SeenGraphs.Contains(Graph))
			{
				SeenGraphs.Add(Graph);
				UniqueGraphs.Add(Graph);
			}
		}
		UniqueGraphs.Sort([](const UEdGraph& A, const UEdGraph& B)
		{
			return A.GetPathName() < B.GetPathName();
		});

		UClass* OwnerClass = AnimBlueprint->SkeletonGeneratedClass ? AnimBlueprint->SkeletonGeneratedClass.Get() : AnimBlueprint->GeneratedClass.Get();

		FString TopoCanonical;
		FString ParamsCanonical;
		TopoCanonical.Reserve(8192);
		ParamsCanonical.Reserve(8192);

		for (UEdGraph* Graph : UniqueGraphs)
		{
			const FString GraphPath = Graph->GetPathName();
			const FString GraphClass = Graph->GetClass()->GetPathName();
			TopoCanonical += FString::Printf(TEXT("G|%s|%s\n"), *GraphPath, *GraphClass);
			ParamsCanonical += FString::Printf(TEXT("G|%s\n"), *GraphPath);

			TArray<UEdGraphNode*> SortedNodes;
			SortedNodes.Reserve(Graph->Nodes.Num());
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (Node)
				{
					SortedNodes.Add(Node);
				}
			}
			SortedNodes.Sort([](const UEdGraphNode& A, const UEdGraphNode& B)
			{
				const FString GuidA = FormatGuid(A.NodeGuid);
				const FString GuidB = FormatGuid(B.NodeGuid);
				return GuidA != GuidB ? (GuidA < GuidB) : (A.GetName() < B.GetName());
			});

			for (UEdGraphNode* Node : SortedNodes)
			{
				const FString NodeGuid = FormatGuid(Node->NodeGuid);
				const FString NodeClass = Node->GetClass()->GetPathName();
				TopoCanonical += FString::Printf(TEXT(" N|%s|%s\n"), *NodeGuid, *NodeClass);
				ParamsCanonical += FString::Printf(TEXT(" N|%s|%s|en=%d\n"), *NodeGuid, *NodeClass, static_cast<int32>(Node->GetDesiredEnabledState()));

				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (!Pin || Pin->bHidden)
					{
						continue;
					}
					TArray<FString> Links;
					Links.Reserve(Pin->LinkedTo.Num());
					for (const UEdGraphPin* Linked : Pin->LinkedTo)
					{
						if (Linked && Linked->GetOwningNode())
						{
							Links.Add(FString::Printf(TEXT("%s.%s"), *FormatGuid(Linked->GetOwningNode()->NodeGuid), *Linked->PinName.ToString()));
						}
					}
					Links.Sort();

					TopoCanonical += FString::Printf(TEXT("  P|%s|%d|"), *Pin->PinName.ToString(), static_cast<int32>(Pin->Direction));
					for (const FString& Link : Links)
					{
						TopoCanonical += Link;
						TopoCanonical += TEXT(",");
					}
					TopoCanonical += TEXT("\n");

					const FString DefaultObjPath = Pin->DefaultObject ? Pin->DefaultObject->GetPathName() : FString();
					if (!Pin->DefaultValue.IsEmpty() || !DefaultObjPath.IsEmpty() || !Pin->AutogeneratedDefaultValue.IsEmpty())
					{
						ParamsCanonical += FString::Printf(
							TEXT("  P|%s|dv=%s|do=%s|adv=%s\n"),
							*Pin->PinName.ToString(),
							*Pin->DefaultValue,
							*DefaultObjPath,
							*Pin->AutogeneratedDefaultValue);
					}
				}

				if (const UAnimStateTransitionNode* TransNode = Cast<UAnimStateTransitionNode>(Node))
				{
					ParamsCanonical += FString::Printf(
						TEXT("  TR|dur=%u|blend=%d|prio=%d|logic=%d|bi=%d|dis=%d|auto=%d|autotr=%u|minre=%u|sync=%s|curve=%s|sn=%s|en=%s|in=%s\n"),
						FloatToBitsLocal(TransNode->CrossfadeDuration),
						static_cast<int32>(TransNode->BlendMode),
						TransNode->PriorityOrder,
						static_cast<int32>(TransNode->LogicType.GetValue()),
						TransNode->Bidirectional ? 1 : 0,
						TransNode->bDisabled ? 1 : 0,
						TransNode->bAutomaticRuleBasedOnSequencePlayerInState ? 1 : 0,
						FloatToBitsLocal(TransNode->AutomaticRuleTriggerTime),
						FloatToBitsLocal(TransNode->MinTimeBeforeReentry),
						*TransNode->SyncGroupNameToRequireValidMarkersRule.ToString(),
						TransNode->CustomBlendCurve ? *TransNode->CustomBlendCurve->GetPathName() : TEXT(""),
						*TransNode->TransitionStart.NotifyName.ToString(),
						*TransNode->TransitionEnd.NotifyName.ToString(),
						*TransNode->TransitionInterrupt.NotifyName.ToString());
				}

				if (UAnimGraphNode_Base* AnimNode = Cast<UAnimGraphNode_Base>(Node))
				{
					if (MonolithAnimNodeBindingReader::HasAnyFunctionBinding(AnimNode))
					{
						TSharedPtr<FJsonObject> FnObj = MakeShared<FJsonObject>();
						FnObj->SetObjectField(TEXT("init"), MonolithAnimNodeBindingReader::SerializeFunctionBinding(AnimNode->InitialUpdateFunction, OwnerClass));
						FnObj->SetObjectField(TEXT("rel"), MonolithAnimNodeBindingReader::SerializeFunctionBinding(AnimNode->BecomeRelevantFunction, OwnerClass));
						FnObj->SetObjectField(TEXT("upd"), MonolithAnimNodeBindingReader::SerializeFunctionBinding(AnimNode->UpdateFunction, OwnerClass));
						ParamsCanonical += TEXT("  FN|") + EncodeCompactJson(FnObj) + TEXT("\n");
					}
					TSharedPtr<FJsonObject> PinBindObj = MakeShared<FJsonObject>();
					if (MonolithAnimNodeBindingReader::SerializeCompactPinBindings(AnimNode, PinBindObj))
					{
						ParamsCanonical += TEXT("  PB|") + EncodeCompactJson(PinBindObj) + TEXT("\n");
					}
				}

				if (Node->GetClass()->GetName() == TEXT("K2Node_PropertyAccess"))
				{
					TSharedPtr<FJsonObject> PAObj = MakeShared<FJsonObject>();
					MonolithPropertyAccessReader::SerializePropertyAccessBlock(Node, PAObj);
					ParamsCanonical += TEXT("  PA|") + EncodeCompactJson(PAObj) + TEXT("\n");
				}
			}
		}

		OutTopologyFingerprint = HashUtf8Blake3(TopoCanonical);
		OutAuthoredParamsFingerprint = HashUtf8Blake3(ParamsCanonical);
	}

	struct FParentLinkProvenance
	{
		FString ParentInstancePath;
		FString ParentNodeProperty;
		FString ParentNodeGuid;
		FString LinkKind;
		FString LayerInterface;
		FString LayerName;
		FString DynamicLinkFunction;
	};

	FString ResolveNodeGuidForPropertyIndex(const UClass* OwnerClass, int32 PropertyArrayPos)
	{
#if WITH_EDITORONLY_DATA
		const UAnimBlueprintGeneratedClass* AnimClass = Cast<UAnimBlueprintGeneratedClass>(OwnerClass);
		if (!AnimClass)
		{
			return FString();
		}
		if (const UEdGraphNode* VisualNode = AnimClass->GetVisualNodeFromNodePropertyIndex(PropertyArrayPos, EPropertySearchMode::Hierarchy))
		{
			return FormatGuid(VisualNode->NodeGuid);
		}
#endif
		return FString();
	}

	void CollectLinkedProvenanceRecursive(
		UAnimInstance* RootAnim,
		TMap<const UAnimInstance*, FParentLinkProvenance>& OutProvenance)
	{
		if (!IsValid(RootAnim))
		{
			return;
		}

		TArray<UAnimInstance*> Queue;
		TSet<const UAnimInstance*> Visited;
		Queue.Add(RootAnim);
		Visited.Add(RootAnim);

		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			UAnimInstance* Current = Queue[Head];
			if (!IsValid(Current) || Current->IsRunningParallelEvaluation())
			{
				continue;
			}
			const UClass* CurrentClass = Current->GetClass();
			const IAnimClassInterface* Interface = IAnimClassInterface::GetFromClass(CurrentClass);
			if (!Interface)
			{
				continue;
			}

			const TArray<FStructProperty*>& AllProps = Interface->GetAnimNodeProperties();
			TMap<const FStructProperty*, int32> PropToArrayPos;
			PropToArrayPos.Reserve(AllProps.Num());
			for (int32 Idx = 0; Idx < AllProps.Num(); ++Idx)
			{
				PropToArrayPos.Add(AllProps[Idx], Idx);
			}

			auto InspectLinkArray = [&](const TArray<FStructProperty*>& LinkProps, bool bIsLayerArray)
			{
				for (const FStructProperty* Prop : LinkProps)
				{
					if (!Prop || !Prop->Struct || !Prop->Struct->IsChildOf(FAnimNode_LinkedAnimGraph::StaticStruct()))
					{
						continue;
					}
					const FAnimNode_LinkedAnimGraph* GraphNode = Prop->ContainerPtrToValuePtr<FAnimNode_LinkedAnimGraph>(Current);
					if (!GraphNode)
					{
						continue;
					}
					UAnimInstance* Target = GraphNode->GetTargetInstance<UAnimInstance>();
					if (!IsValid(Target))
					{
						continue;
					}

					if (!OutProvenance.Contains(Target))
					{
						FParentLinkProvenance Info;
						Info.ParentInstancePath = Current->GetPathName();
						Info.ParentNodeProperty = Prop->GetName();
						Info.DynamicLinkFunction = GraphNode->GetDynamicLinkFunctionName().ToString();
						if (const int32* ArrayPosPtr = PropToArrayPos.Find(Prop))
						{
							Info.ParentNodeGuid = ResolveNodeGuidForPropertyIndex(CurrentClass, *ArrayPosPtr);
						}
						if (bIsLayerArray || Prop->Struct->IsChildOf(FAnimNode_LinkedAnimLayer::StaticStruct()))
						{
							const FAnimNode_LinkedAnimLayer* LayerNode = Prop->ContainerPtrToValuePtr<FAnimNode_LinkedAnimLayer>(Current);
							Info.LinkKind = TEXT("linked_anim_layer");
							if (LayerNode)
							{
								Info.LayerName = LayerNode->Layer.ToString();
								Info.LayerInterface = LayerNode->Interface ? LayerNode->Interface->GetPathName() : FString();
							}
						}
						else
						{
							Info.LinkKind = TEXT("linked_anim_graph");
						}
						OutProvenance.Add(Target, MoveTemp(Info));
					}

					if (!Visited.Contains(Target))
					{
						Visited.Add(Target);
						Queue.Add(Target);
					}
				}
			};

			InspectLinkArray(Interface->GetLinkedAnimLayerNodeProperties(), true);
			InspectLinkArray(Interface->GetLinkedAnimGraphNodeProperties(), false);
		}
	}
} // namespace

bool ResolveAnimBlueprintAndClass(
	const FString& AssetOrClassPath,
	UAnimBlueprint*& OutAnimBlueprint,
	UAnimBlueprintGeneratedClass*& OutAnimClass,
	FString& OutError)
{
	OutAnimBlueprint = nullptr;
	OutAnimClass = nullptr;

	if (AssetOrClassPath.IsEmpty() || AssetOrClassPath.Len() > 1024)
	{
		OutError = TEXT("asset_path must be a nonempty bounded path");
		return false;
	}

	// Case 1: Generated class path (/Game/.../ABP_Foo.ABP_Foo_C)
	if (AssetOrClassPath.EndsWith(TEXT("_C")))
	{
		UClass* FoundClass = FindObject<UClass>(nullptr, *AssetOrClassPath);
		if (!FoundClass)
		{
			FoundClass = Cast<UClass>(StaticLoadObject(UClass::StaticClass(), nullptr, *AssetOrClassPath, nullptr, LOAD_NoWarn));
		}
		OutAnimClass = Cast<UAnimBlueprintGeneratedClass>(FoundClass);
		if (OutAnimClass)
		{
			OutAnimBlueprint = Cast<UAnimBlueprint>(OutAnimClass->ClassGeneratedBy);
			return true;
		}
	}

	// Case 2: AnimBlueprint asset path (/Game/.../ABP_Foo or /Game/.../ABP_Foo.ABP_Foo)
	OutAnimBlueprint = FMonolithAssetUtils::LoadAssetByPath<UAnimBlueprint>(AssetOrClassPath);
	if (OutAnimBlueprint)
	{
		OutAnimClass = Cast<UAnimBlueprintGeneratedClass>(OutAnimBlueprint->GeneratedClass);
		if (!OutAnimClass)
		{
			OutError = TEXT("AnimBlueprint has no compiled UAnimBlueprintGeneratedClass");
			return false;
		}
		return true;
	}

	OutError = FString::Printf(TEXT("AnimBlueprint or UAnimBlueprintGeneratedClass not found: %s"), *AssetOrClassPath);
	return false;
}

FCompiledMappingResult ExtractCompiledMapping(
	UAnimBlueprint* AnimBlueprint,
	UAnimBlueprintGeneratedClass* AnimClass,
	const FCompiledMappingQueryOptions& Options)
{
	FCompiledMappingResult Out;
	if (!AnimClass)
	{
		Out.Error = TEXT("valid UAnimBlueprintGeneratedClass required");
		return Out;
	}

	Out.AssetPath = AnimBlueprint ? AnimBlueprint->GetPathName() : FString();
	Out.GeneratedClassPath = AnimClass->GetPathName();

	const FMonolithAnimBindingTracker::FClassGenerationSnapshot GenSnap =
		FMonolithAnimBindingTracker::Get().ObserveClassGeneration(AnimClass);
	Out.CompileGeneration = GenSnap.CompileGeneration;
	Out.CompiledLayoutFingerprint = GenSnap.CompiledLayoutFingerprint;
	Out.bCompileInProgress = GenSnap.bCompileInProgress;

	if (GenSnap.bCompileInProgress)
	{
		Out.Error = TEXT("compile_in_progress_generated_class_layout_not_ready");
		return Out;
	}

	ComputeSourceFingerprints(AnimBlueprint, Out.SourceTopologyFingerprint, Out.AuthoredParamsFingerprint);

	const TArray<FStructProperty*>& AnimNodeProperties = AnimClass->GetAnimNodeProperties();
	const TArray<FBakedAnimationStateMachine>& BakedMachines = AnimClass->GetBakedStateMachines();

	// Build runtime BakedMachineIndex -> StateMachine FStructProperty lookup via CDO (read-only).
	struct FRuntimeMachinePropInfo
	{
		int32 AllocatedNodeIndex = INDEX_NONE;
		int32 PropertyArrayPos = INDEX_NONE;
		FString NodeProperty;
		FString StructPath;
	};
	TMap<int32, TArray<FRuntimeMachinePropInfo>> BakedIdxToRuntimeMachineProps;
	const UObject* DefaultObj = AnimClass->GetDefaultObject(false);
	for (int32 ArrayPos = 0; ArrayPos < FMath::Min(AnimNodeProperties.Num(), MaxScannedAnimNodeProperties); ++ArrayPos)
	{
		const FStructProperty* Prop = AnimNodeProperties[ArrayPos];
		if (!Prop || !Prop->Struct || !Prop->Struct->IsChildOf(FAnimNode_StateMachine::StaticStruct()))
		{
			continue;
		}
		const int32 AllocatedIdx = PropertyArrayPosToAllocatedIndex(ArrayPos, AnimNodeProperties.Num());
		if (DefaultObj)
		{
			const FAnimNode_StateMachine* MachineNode = Prop->ContainerPtrToValuePtr<FAnimNode_StateMachine>(DefaultObj);
			if (MachineNode && BakedMachines.IsValidIndex(MachineNode->StateMachineIndexInClass))
			{
				FRuntimeMachinePropInfo Info;
				Info.AllocatedNodeIndex = AllocatedIdx;
				Info.PropertyArrayPos = ArrayPos;
				Info.NodeProperty = Prop->GetName();
				Info.StructPath = Prop->Struct->GetPathName();
				BakedIdxToRuntimeMachineProps.FindOrAdd(MachineNode->StateMachineIndexInClass).Add(MoveTemp(Info));
			}
		}
	}

	TArray<TSharedPtr<FJsonValue>> NodesArr;
	TArray<TSharedPtr<FJsonValue>> MachinesArr;
	TArray<TSharedPtr<FJsonValue>> RuntimeOnlyUnmappedArr;
	TArray<TSharedPtr<FJsonValue>> FoldedPinsArr;

	int32 UniqueNodeMappings = 0;
	int32 MissingNodeMappings = 0;
	int32 AmbiguousNodeMappings = 0;
	TSet<int32> MappedPropertyArrayPositions;

#if WITH_EDITORONLY_DATA
	TArray<const UBlueprintGeneratedClass*> Hierarchy;
	if (Options.bIncludeHierarchy)
	{
		UBlueprintGeneratedClass::GetGeneratedClassesHierarchy(AnimClass, Hierarchy);
	}
	else
	{
		Hierarchy.Add(AnimClass);
	}

	struct FGuidIndexHit
	{
		FString OwnerClassPath;
		int32 AllocatedIndex = INDEX_NONE;
	};
	TMap<FGuid, TArray<FGuidIndexHit>> GuidToHits;
	TMap<int32, const UEdGraphNode*> AllocatedIdxToSourceNode;
	int32 TotalDebugGuidEntries = 0;

	for (const UBlueprintGeneratedClass* BPGC : Hierarchy)
	{
		const UAnimBlueprintGeneratedClass* HierarchyAnimClass = Cast<UAnimBlueprintGeneratedClass>(BPGC);
		if (!HierarchyAnimClass)
		{
			continue;
		}
		const FAnimBlueprintDebugData& DebugData = HierarchyAnimClass->AnimBlueprintDebugData;
		const FString OwnerClassPath = HierarchyAnimClass->GetPathName();

		for (const TPair<FGuid, int32>& Pair : DebugData.NodeGuidToIndexMap)
		{
			++TotalDebugGuidEntries;
			TArray<FGuidIndexHit>& Hits = GuidToHits.FindOrAdd(Pair.Key);
			const bool bAlreadyHasIndex = Hits.ContainsByPredicate([&Pair](const FGuidIndexHit& Existing)
			{
				return Existing.AllocatedIndex == Pair.Value;
			});
			if (!bAlreadyHasIndex)
			{
				Hits.Add({ OwnerClassPath, Pair.Value });
			}
		}

		for (const TPair<int32, TWeakObjectPtr<const UEdGraphNode>>& Pair : DebugData.NodePropertyIndexToNodeMap)
		{
			if (!AllocatedIdxToSourceNode.Contains(Pair.Key) && Pair.Value.IsValid())
			{
				AllocatedIdxToSourceNode.Add(Pair.Key, Pair.Value.Get());
			}
		}
	}

	const bool bHasDebugData = (TotalDebugGuidEntries > 0) || (AnimNodeProperties.Num() == 0);
	Out.DebugMappingStatus = bHasDebugData ? TEXT("available") : TEXT("unavailable");

	// 1. Source AnimGraphNodes -> Compiled Properties
	if (AnimBlueprint)
	{
		TArray<UEdGraph*> AllGraphs;
		AnimBlueprint->GetAllGraphs(AllGraphs);
		TSet<const UEdGraph*> SeenGraphs;
		TArray<UEdGraph*> UniqueGraphs;
		for (UEdGraph* Graph : AllGraphs)
		{
			if (Graph && !SeenGraphs.Contains(Graph))
			{
				SeenGraphs.Add(Graph);
				UniqueGraphs.Add(Graph);
			}
		}
		UniqueGraphs.Sort([](const UEdGraph& A, const UEdGraph& B) { return A.GetPathName() < B.GetPathName(); });

		for (UEdGraph* Graph : UniqueGraphs)
		{
			const FString GraphPath = Graph->GetPathName();
			if (!Options.FilterGraphPath.IsEmpty() && GraphPath != Options.FilterGraphPath && Graph->GetName() != Options.FilterGraphPath)
			{
				continue;
			}

			for (UEdGraphNode* Node : Graph->Nodes)
			{
				const UAnimGraphNode_Base* AnimNode = Cast<UAnimGraphNode_Base>(Node);
				if (!AnimNode)
				{
					continue;
				}
				const FString GuidStr = FormatGuid(AnimNode->NodeGuid);
				const FString NodeClassName = AnimNode->GetClass()->GetName();
				if (!Options.FilterNodeGuid.IsEmpty() && !GuidStr.Equals(Options.FilterNodeGuid, ESearchCase::IgnoreCase))
				{
					continue;
				}
				if (!Options.FilterNodeClass.IsEmpty() && !NodeClassName.Contains(Options.FilterNodeClass))
				{
					continue;
				}

				TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
				TSharedPtr<FJsonObject> SourceObj = MakeShared<FJsonObject>();
				SourceObj->SetStringField(TEXT("asset_path"), Out.AssetPath);
				SourceObj->SetStringField(TEXT("graph_path"), GraphPath);
				SourceObj->SetStringField(TEXT("graph_class"), Graph->GetClass()->GetPathName());
				SourceObj->SetStringField(TEXT("node_guid"), GuidStr);
				SourceObj->SetStringField(TEXT("node_name"), AnimNode->GetName());
				SourceObj->SetStringField(TEXT("node_class"), NodeClassName);
				SourceObj->SetStringField(TEXT("display_name"), AnimNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
				Row->SetObjectField(TEXT("source"), SourceObj);

				TArray<TSharedPtr<FJsonValue>> BindingsArr;
				FString MappingStatus;

				if (!bHasDebugData)
				{
					MappingStatus = TEXT("unavailable");
				}
				else if (const TArray<FGuidIndexHit>* Hits = GuidToHits.Find(AnimNode->NodeGuid))
				{
					int32 ValidBindings = 0;
					for (const FGuidIndexHit& Hit : *Hits)
					{
						FCompiledPropertyLookup Lookup;
						TSharedPtr<FJsonObject> BindObj = MakeShared<FJsonObject>();
						BindObj->SetStringField(TEXT("owner_class_path"), Hit.OwnerClassPath);
						BindObj->SetNumberField(TEXT("allocated_node_index"), Hit.AllocatedIndex);
						if (ResolveAllocatedIndex(AnimNodeProperties, Hit.AllocatedIndex, Lookup))
						{
							++ValidBindings;
							MappedPropertyArrayPositions.Add(Lookup.PropertyArrayPos);
							BindObj->SetNumberField(TEXT("property_array_pos"), Lookup.PropertyArrayPos);
							BindObj->SetStringField(TEXT("node_property"), Lookup.PropertyName);
							BindObj->SetStringField(TEXT("runtime_struct_type"), Lookup.StructPath);
							BindObj->SetStringField(TEXT("status"), TEXT("resolved"));
						}
						else
						{
							BindObj->SetNumberField(TEXT("property_array_pos"), INDEX_NONE);
							BindObj->SetStringField(TEXT("status"), TEXT("index_out_of_range"));
						}
						BindingsArr.Add(MakeShared<FJsonValueObject>(BindObj));
					}

					if (ValidBindings == 1 && Hits->Num() == 1)
					{
						MappingStatus = TEXT("unique");
						++UniqueNodeMappings;
					}
					else if (ValidBindings > 1 || Hits->Num() > 1)
					{
						MappingStatus = TEXT("ambiguous");
						++AmbiguousNodeMappings;
					}
					else
					{
						MappingStatus = TEXT("missing");
						++MissingNodeMappings;
					}
				}
				else
				{
					MappingStatus = TEXT("missing");
					++MissingNodeMappings;
				}

				Row->SetStringField(TEXT("mapping_status"), MappingStatus);
				Row->SetArrayField(TEXT("compiled_bindings"), BindingsArr);
				NodesArr.Add(MakeShared<FJsonValueObject>(Row));
			}
		}
	}

	// 2. State Machines, States, Transitions (with TMultiMap 1-to-N for StateAlias), and StateAliases
	TSet<int32> CoveredBakedMachineIndices;
	for (const UBlueprintGeneratedClass* BPGC : Hierarchy)
	{
		const UAnimBlueprintGeneratedClass* HierarchyAnimClass = Cast<UAnimBlueprintGeneratedClass>(BPGC);
		if (!HierarchyAnimClass)
		{
			continue;
		}
		const FAnimBlueprintDebugData& DebugData = HierarchyAnimClass->AnimBlueprintDebugData;

		for (const TPair<TWeakObjectPtr<const UEdGraph>, FStateMachineDebugData>& SMPair : DebugData.StateMachineDebugData)
		{
			const UEdGraph* SMGraph = SMPair.Key.Get();
			const FStateMachineDebugData& SMDebug = SMPair.Value;
			const int32 BakedMachineIdx = SMDebug.MachineIndex;
			if (!BakedMachines.IsValidIndex(BakedMachineIdx) || CoveredBakedMachineIndices.Contains(BakedMachineIdx))
			{
				continue;
			}
			CoveredBakedMachineIndices.Add(BakedMachineIdx);
			const FBakedAnimationStateMachine& BakedMachine = BakedMachines[BakedMachineIdx];

			TSharedPtr<FJsonObject> MachineObj = MakeShared<FJsonObject>();
			MachineObj->SetStringField(TEXT("machine_name"), BakedMachine.MachineName.ToString());
			MachineObj->SetStringField(TEXT("source_graph_path"), SMGraph ? SMGraph->GetPathName() : FString());
			MachineObj->SetNumberField(TEXT("baked_machine_index"), BakedMachineIdx);
			MachineObj->SetNumberField(TEXT("initial_state_index"), BakedMachine.InitialState);

			const UAnimGraphNode_StateMachineBase* MachineSourceNode = SMDebug.MachineInstanceNode.Get();
			MachineObj->SetStringField(TEXT("machine_node_guid"), MachineSourceNode ? FormatGuid(MachineSourceNode->NodeGuid) : FString());
			MachineObj->SetStringField(TEXT("machine_source_node_name"), MachineSourceNode ? MachineSourceNode->GetName() : FString());

			// Resolve runtime FAnimNode_StateMachine property via NodeGuid first, then CDO cross-check.
			FString MachineMappingStatus = TEXT("missing");
			if (MachineSourceNode)
			{
				if (const TArray<FGuidIndexHit>* Hits = GuidToHits.Find(MachineSourceNode->NodeGuid))
				{
					FCompiledPropertyLookup Lookup;
					if (Hits->Num() == 1 && ResolveAllocatedIndex(AnimNodeProperties, (*Hits)[0].AllocatedIndex, Lookup))
					{
						MachineObj->SetNumberField(TEXT("allocated_node_index"), Lookup.AllocatedNodeIndex);
						MachineObj->SetNumberField(TEXT("property_array_pos"), Lookup.PropertyArrayPos);
						MachineObj->SetStringField(TEXT("machine_node_property"), Lookup.PropertyName);
						MachineObj->SetStringField(TEXT("runtime_struct_type"), Lookup.StructPath);
						MachineMappingStatus = TEXT("unique");
					}
					else if (Hits->Num() > 1)
					{
						MachineMappingStatus = TEXT("ambiguous");
					}
				}
			}
			if (MachineMappingStatus == TEXT("missing"))
			{
				if (const TArray<FRuntimeMachinePropInfo>* RuntimeProps = BakedIdxToRuntimeMachineProps.Find(BakedMachineIdx))
				{
					if (RuntimeProps->Num() == 1)
					{
						MachineObj->SetNumberField(TEXT("allocated_node_index"), (*RuntimeProps)[0].AllocatedNodeIndex);
						MachineObj->SetNumberField(TEXT("property_array_pos"), (*RuntimeProps)[0].PropertyArrayPos);
						MachineObj->SetStringField(TEXT("machine_node_property"), (*RuntimeProps)[0].NodeProperty);
						MachineObj->SetStringField(TEXT("runtime_struct_type"), (*RuntimeProps)[0].StructPath);
						MachineMappingStatus = TEXT("runtime_only_by_baked_index");
					}
					else if (RuntimeProps->Num() > 1)
					{
						MachineMappingStatus = TEXT("ambiguous");
					}
				}
			}
			MachineObj->SetStringField(TEXT("mapping_status"), MachineMappingStatus);

			// States
			TArray<TSharedPtr<FJsonValue>> StatesArr;
			for (int32 SIdx = 0; SIdx < BakedMachine.States.Num(); ++SIdx)
			{
				const FBakedAnimationState& BakedState = BakedMachine.States[SIdx];
				const TWeakObjectPtr<UAnimStateNodeBase>* SourceStatePtr = SMDebug.StateIndexToNode.Find(SIdx);
				const UAnimStateNodeBase* SourceState = SourceStatePtr ? SourceStatePtr->Get() : nullptr;

				TSharedPtr<FJsonObject> StateObj = MakeShared<FJsonObject>();
				StateObj->SetNumberField(TEXT("baked_state_index"), SIdx);
				StateObj->SetStringField(TEXT("state_name"), BakedState.StateName.ToString());
				StateObj->SetBoolField(TEXT("is_conduit"), BakedState.bIsAConduit);
				StateObj->SetBoolField(TEXT("always_reset_on_entry"), BakedState.bAlwaysResetOnEntry);
				StateObj->SetStringField(TEXT("state_guid"), SourceState ? FormatGuid(SourceState->NodeGuid) : FString());
				StateObj->SetStringField(TEXT("source_node_name"), SourceState ? SourceState->GetName() : FString());
				const UEdGraph* BoundGraph = SourceState ? SourceState->GetBoundGraph() : nullptr;
				StateObj->SetStringField(TEXT("bound_graph_path"), BoundGraph ? BoundGraph->GetPathName() : FString());
				StateObj->SetStringField(TEXT("mapping_status"), SourceState ? TEXT("unique") : TEXT("runtime_only"));

				StateObj->SetNumberField(TEXT("state_root_node_index"), BakedState.StateRootNodeIndex);
				FCompiledPropertyLookup RootLookup;
				if (ResolveAllocatedIndex(AnimNodeProperties, BakedState.StateRootNodeIndex, RootLookup))
				{
					StateObj->SetStringField(TEXT("state_root_node_property"), RootLookup.PropertyName);
				}

				TArray<TSharedPtr<FJsonValue>> PlayersArr;
				for (int32 PlayerAllocIdx : BakedState.PlayerNodeIndices)
				{
					TSharedPtr<FJsonObject> PObj = MakeShared<FJsonObject>();
					PObj->SetNumberField(TEXT("allocated_node_index"), PlayerAllocIdx);
					FCompiledPropertyLookup PLookup;
					if (ResolveAllocatedIndex(AnimNodeProperties, PlayerAllocIdx, PLookup))
					{
						PObj->SetNumberField(TEXT("property_array_pos"), PLookup.PropertyArrayPos);
						PObj->SetStringField(TEXT("node_property"), PLookup.PropertyName);
						PObj->SetStringField(TEXT("runtime_struct_type"), PLookup.StructPath);
					}
					if (const UEdGraphNode* const* SrcPlayer = AllocatedIdxToSourceNode.Find(PlayerAllocIdx))
					{
						if (*SrcPlayer)
						{
							PObj->SetStringField(TEXT("source_node_guid"), FormatGuid((*SrcPlayer)->NodeGuid));
							PObj->SetStringField(TEXT("source_node_name"), (*SrcPlayer)->GetName());
						}
					}
					PlayersArr.Add(MakeShared<FJsonValueObject>(PObj));
				}
				StateObj->SetArrayField(TEXT("players"), PlayersArr);

				TArray<TSharedPtr<FJsonValue>> LayersArr;
				for (int32 LayerAllocIdx : BakedState.LayerNodeIndices)
				{
					LayersArr.Add(MakeShared<FJsonValueNumber>(LayerAllocIdx));
				}
				StateObj->SetArrayField(TEXT("layer_node_indices"), LayersArr);
				StatesArr.Add(MakeShared<FJsonValueObject>(StateObj));
			}
			MachineObj->SetArrayField(TEXT("states"), StatesArr);

			// Index FBakedStateExitTransition by TransitionIndex for CanTakeDelegateIndex lookup.
			TMap<int32, TArray<const FBakedStateExitTransition*>> ExitRulesByTransitionIdx;
			for (const FBakedAnimationState& BakedState : BakedMachine.States)
			{
				for (const FBakedStateExitTransition& ExitRule : BakedState.Transitions)
				{
					ExitRulesByTransitionIdx.FindOrAdd(ExitRule.TransitionIndex).Add(&ExitRule);
				}
			}

			// Transitions (preserving TMultiMap 1-to-N for UAnimStateAliasNode!)
			TArray<TWeakObjectPtr<UEdGraphNode>> UniqueTransitionKeys;
			for (const TPair<TWeakObjectPtr<UEdGraphNode>, int32>& TP : SMDebug.NodeToTransitionIndex)
			{
				if (!UniqueTransitionKeys.Contains(TP.Key))
				{
					UniqueTransitionKeys.Add(TP.Key);
				}
			}

			TSet<int32> CoveredBakedTransitionIndices;
			TArray<TSharedPtr<FJsonValue>> TransitionsArr;
			for (const TWeakObjectPtr<UEdGraphNode>& KeyWeak : UniqueTransitionKeys)
			{
				TArray<int32> BakedTransIndices;
				SMDebug.NodeToTransitionIndex.MultiFind(KeyWeak, BakedTransIndices);
				BakedTransIndices.Sort();

				const UEdGraphNode* RawNode = KeyWeak.Get();
				const UAnimStateTransitionNode* TransNode = Cast<UAnimStateTransitionNode>(RawNode);

				TSharedPtr<FJsonObject> TObj = MakeShared<FJsonObject>();
				TObj->SetStringField(TEXT("transition_guid"), RawNode ? FormatGuid(RawNode->NodeGuid) : FString());
				TObj->SetStringField(TEXT("source_node_name"), RawNode ? RawNode->GetName() : FString());
				const UEdGraph* RuleGraph = TransNode ? TransNode->GetBoundGraph() : nullptr;
				TObj->SetStringField(TEXT("bound_graph_path"), RuleGraph ? RuleGraph->GetPathName() : FString());
				if (TransNode)
				{
					SetFiniteNumberOrNull(TObj, TEXT("authored_crossfade_duration"), TransNode->CrossfadeDuration);
					TObj->SetStringField(TEXT("authored_blend_mode"), BlendOptionToString(TransNode->BlendMode));
					TObj->SetNumberField(TEXT("priority_order"), TransNode->PriorityOrder);
					TObj->SetBoolField(TEXT("bidirectional"), TransNode->Bidirectional);
					TObj->SetBoolField(TEXT("disabled"), TransNode->bDisabled);
				}

				TObj->SetBoolField(TEXT("is_alias_expanded"), BakedTransIndices.Num() > 1);
				TObj->SetStringField(TEXT("mapping_status"),
					BakedTransIndices.IsEmpty() ? TEXT("missing") :
					(BakedTransIndices.Num() == 1 ? TEXT("unique") : TEXT("multiple")));

				TArray<TSharedPtr<FJsonValue>> BakedInstancesArr;
				for (int32 TIdx : BakedTransIndices)
				{
					CoveredBakedTransitionIndices.Add(TIdx);
					TSharedPtr<FJsonObject> BObj = MakeShared<FJsonObject>();
					BObj->SetNumberField(TEXT("baked_transition_index"), TIdx);
					if (BakedMachine.Transitions.IsValidIndex(TIdx))
					{
						const FAnimationTransitionBetweenStates& BakedTrans = BakedMachine.Transitions[TIdx];
						BObj->SetNumberField(TEXT("previous_state_index"), BakedTrans.PreviousState);
						BObj->SetNumberField(TEXT("next_state_index"), BakedTrans.NextState);
						BObj->SetStringField(TEXT("previous_state_name"),
							BakedMachine.States.IsValidIndex(BakedTrans.PreviousState) ? BakedMachine.States[BakedTrans.PreviousState].StateName.ToString() : FString());
						BObj->SetStringField(TEXT("next_state_name"),
							BakedMachine.States.IsValidIndex(BakedTrans.NextState) ? BakedMachine.States[BakedTrans.NextState].StateName.ToString() : FString());
						SetFiniteNumberOrNull(BObj, TEXT("crossfade_duration"), BakedTrans.CrossfadeDuration);
						BObj->SetStringField(TEXT("blend_mode"), BlendOptionToString(BakedTrans.BlendMode));
						BObj->SetStringField(TEXT("logic_type"), LogicTypeToString(BakedTrans.LogicType.GetValue()));
					}

					TArray<TSharedPtr<FJsonValue>> DelegatesArr;
					if (const TArray<const FBakedStateExitTransition*>* Rules = ExitRulesByTransitionIdx.Find(TIdx))
					{
						for (const FBakedStateExitTransition* Rule : *Rules)
						{
							TSharedPtr<FJsonObject> DObj = MakeShared<FJsonObject>();
							DObj->SetNumberField(TEXT("can_take_delegate_node_index"), Rule->CanTakeDelegateIndex);
							DObj->SetNumberField(TEXT("custom_result_node_index"), Rule->CustomResultNodeIndex);
							DObj->SetBoolField(TEXT("desired_return_value"), Rule->bDesiredTransitionReturnValue);
							DObj->SetBoolField(TEXT("automatic_remaining_time_rule"), Rule->bAutomaticRemainingTimeRule);
							FCompiledPropertyLookup DelLookup;
							if (ResolveAllocatedIndex(AnimNodeProperties, Rule->CanTakeDelegateIndex, DelLookup))
							{
								DObj->SetNumberField(TEXT("property_array_pos"), DelLookup.PropertyArrayPos);
								DObj->SetStringField(TEXT("node_property"), DelLookup.PropertyName);
								DObj->SetStringField(TEXT("runtime_struct_type"), DelLookup.StructPath);
							}
							DelegatesArr.Add(MakeShared<FJsonValueObject>(DObj));
						}
					}
					BObj->SetArrayField(TEXT("exit_rules"), DelegatesArr);
					BakedInstancesArr.Add(MakeShared<FJsonValueObject>(BObj));
				}
				TObj->SetArrayField(TEXT("baked_transitions"), BakedInstancesArr);
				TransitionsArr.Add(MakeShared<FJsonValueObject>(TObj));
			}

			// Emit any baked transitions without source debug entries honestly.
			for (int32 TIdx = 0; TIdx < BakedMachine.Transitions.Num(); ++TIdx)
			{
				if (CoveredBakedTransitionIndices.Contains(TIdx))
				{
					continue;
				}
				const FAnimationTransitionBetweenStates& BakedTrans = BakedMachine.Transitions[TIdx];
				TSharedPtr<FJsonObject> TObj = MakeShared<FJsonObject>();
				TObj->SetStringField(TEXT("transition_guid"), FString());
				TObj->SetStringField(TEXT("mapping_status"), TEXT("runtime_only"));
				TObj->SetNumberField(TEXT("baked_transition_index"), TIdx);
				TObj->SetNumberField(TEXT("previous_state_index"), BakedTrans.PreviousState);
				TObj->SetNumberField(TEXT("next_state_index"), BakedTrans.NextState);
				SetFiniteNumberOrNull(TObj, TEXT("crossfade_duration"), BakedTrans.CrossfadeDuration);
				TransitionsArr.Add(MakeShared<FJsonValueObject>(TObj));
			}
			MachineObj->SetArrayField(TEXT("transitions"), TransitionsArr);

			// State Aliases (explicitly preserving 1-to-N expansion pairs)
			TArray<TWeakObjectPtr<UAnimStateAliasNode>> UniqueAliases;
			for (const TPair<TWeakObjectPtr<UAnimStateAliasNode>, FStateMachineDebugData::FStateAliasTransitionStateIndexPair>& AP : SMDebug.StateAliasNodeToTransitionStatePairs)
			{
				if (!UniqueAliases.Contains(AP.Key))
				{
					UniqueAliases.Add(AP.Key);
				}
			}
			TArray<TSharedPtr<FJsonValue>> AliasesArr;
			for (const TWeakObjectPtr<UAnimStateAliasNode>& AliasWeak : UniqueAliases)
			{
				const UAnimStateAliasNode* AliasNode = AliasWeak.Get();
				TArray<FStateMachineDebugData::FStateAliasTransitionStateIndexPair> Pairs;
				SMDebug.StateAliasNodeToTransitionStatePairs.MultiFind(AliasWeak, Pairs);

				TSharedPtr<FJsonObject> AObj = MakeShared<FJsonObject>();
				AObj->SetStringField(TEXT("alias_guid"), AliasNode ? FormatGuid(AliasNode->NodeGuid) : FString());
				AObj->SetStringField(TEXT("alias_name"), AliasNode ? AliasNode->GetStateName() : FString());
				AObj->SetBoolField(TEXT("global_alias"), AliasNode ? AliasNode->bGlobalAlias : false);
				TArray<TSharedPtr<FJsonValue>> ExpandedArr;
				for (const auto& P : Pairs)
				{
					TSharedPtr<FJsonObject> EObj = MakeShared<FJsonObject>();
					EObj->SetNumberField(TEXT("baked_transition_index"), P.TransitionIndex);
					EObj->SetNumberField(TEXT("associated_state_index"), P.AssociatedStateIndex);
					ExpandedArr.Add(MakeShared<FJsonValueObject>(EObj));
				}
				AObj->SetArrayField(TEXT("expanded_transitions"), ExpandedArr);
				AliasesArr.Add(MakeShared<FJsonValueObject>(AObj));
			}
			MachineObj->SetArrayField(TEXT("state_aliases"), AliasesArr);
			MachinesArr.Add(MakeShared<FJsonValueObject>(MachineObj));
		}
	}

	// Emit any BakedStateMachines without debug data honestly (e.g. stripped/unavailable debug data).
	for (int32 MIdx = 0; MIdx < BakedMachines.Num(); ++MIdx)
	{
		if (CoveredBakedMachineIndices.Contains(MIdx))
		{
			continue;
		}
		const FBakedAnimationStateMachine& BakedMachine = BakedMachines[MIdx];
		TSharedPtr<FJsonObject> MachineObj = MakeShared<FJsonObject>();
		MachineObj->SetStringField(TEXT("machine_name"), BakedMachine.MachineName.ToString());
		MachineObj->SetNumberField(TEXT("baked_machine_index"), MIdx);
		MachineObj->SetNumberField(TEXT("initial_state_index"), BakedMachine.InitialState);
		MachineObj->SetStringField(TEXT("mapping_status"), TEXT("unavailable"));
		if (const TArray<FRuntimeMachinePropInfo>* RuntimeProps = BakedIdxToRuntimeMachineProps.Find(MIdx))
		{
			if (RuntimeProps->Num() == 1)
			{
				MachineObj->SetNumberField(TEXT("allocated_node_index"), (*RuntimeProps)[0].AllocatedNodeIndex);
				MachineObj->SetNumberField(TEXT("property_array_pos"), (*RuntimeProps)[0].PropertyArrayPos);
				MachineObj->SetStringField(TEXT("machine_node_property"), (*RuntimeProps)[0].NodeProperty);
			}
		}
		MachinesArr.Add(MakeShared<FJsonValueObject>(MachineObj));
	}

	// 3. Optional folded pin mapping
	if (Options.bIncludeFoldedPins)
	{
		for (const UBlueprintGeneratedClass* BPGC : Hierarchy)
		{
			const UAnimBlueprintGeneratedClass* HierarchyAnimClass = Cast<UAnimBlueprintGeneratedClass>(BPGC);
			if (!HierarchyAnimClass)
			{
				continue;
			}
			for (const TPair<FEdGraphPinReference, FProperty*>& FP : HierarchyAnimClass->AnimBlueprintDebugData.GraphPinToFoldedPropertyMap)
			{
				const UEdGraphPin* Pin = FP.Key.Get();
				const FProperty* FoldedProp = FP.Value;
				TSharedPtr<FJsonObject> FObj = MakeShared<FJsonObject>();
				FObj->SetStringField(TEXT("owner_class_path"), HierarchyAnimClass->GetPathName());
				FObj->SetStringField(TEXT("node_guid"), (Pin && Pin->GetOwningNode()) ? FormatGuid(Pin->GetOwningNode()->NodeGuid) : FString());
				FObj->SetStringField(TEXT("pin_name"), Pin ? Pin->PinName.ToString() : FString());
				FObj->SetStringField(TEXT("folded_property"), FoldedProp ? FoldedProp->GetName() : FString());
				FObj->SetStringField(TEXT("folded_cpp_type"), FoldedProp ? FoldedProp->GetCPPType() : FString());
				FoldedPinsArr.Add(MakeShared<FJsonValueObject>(FObj));
			}
		}
	}

	if (bHasDebugData && (MissingNodeMappings > 0 || AmbiguousNodeMappings > 0))
	{
		Out.DebugMappingStatus = TEXT("partial");
	}
#else
	Out.DebugMappingStatus = TEXT("unavailable");
#endif

	// 4. Runtime-only AnimNodeProperties not matched to any source node (never guessed)
	if (Options.FilterNodeGuid.IsEmpty() && Options.FilterGraphPath.IsEmpty() && Options.FilterNodeClass.IsEmpty())
	{
		for (int32 ArrayPos = 0; ArrayPos < FMath::Min(AnimNodeProperties.Num(), MaxScannedAnimNodeProperties); ++ArrayPos)
		{
			if (MappedPropertyArrayPositions.Contains(ArrayPos))
			{
				continue;
			}
			const FStructProperty* Prop = AnimNodeProperties[ArrayPos];
			if (!Prop || !Prop->Struct)
			{
				continue;
			}
			TSharedPtr<FJsonObject> UObj = MakeShared<FJsonObject>();
			UObj->SetNumberField(TEXT("property_array_pos"), ArrayPos);
			UObj->SetNumberField(TEXT("allocated_node_index"), PropertyArrayPosToAllocatedIndex(ArrayPos, AnimNodeProperties.Num()));
			UObj->SetStringField(TEXT("node_property"), Prop->GetName());
			UObj->SetStringField(TEXT("runtime_struct_type"), Prop->Struct->GetPathName());
			UObj->SetStringField(TEXT("mapping_status"), Out.DebugMappingStatus == TEXT("unavailable") ? TEXT("unavailable") : TEXT("runtime_only_unmapped"));
			RuntimeOnlyUnmappedArr.Add(MakeShared<FJsonValueObject>(UObj));
		}
	}

	Out.ManifestId = HashUtf8Blake3(FString::Printf(
		TEXT("%s|%s|%s|%s|%s|%llu"),
		*Out.AssetPath,
		*Out.GeneratedClassPath,
		*Out.SourceTopologyFingerprint,
		*Out.AuthoredParamsFingerprint,
		*Out.CompiledLayoutFingerprint,
		static_cast<unsigned long long>(Out.CompileGeneration)));

	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("schema"), StructureManifestSchema);
	Root->SetStringField(TEXT("manifest_id"), Out.ManifestId);
	Root->SetStringField(TEXT("asset_path"), Out.AssetPath);
	Root->SetStringField(TEXT("generated_class_path"), Out.GeneratedClassPath);
	Root->SetStringField(TEXT("debug_mapping_status"), Out.DebugMappingStatus);
	Root->SetBoolField(TEXT("compile_in_progress"), Out.bCompileInProgress);
	Root->SetNumberField(TEXT("compile_generation"), static_cast<double>(Out.CompileGeneration));
	Root->SetNumberField(TEXT("anim_node_property_count"), AnimNodeProperties.Num());
	Root->SetNumberField(TEXT("baked_state_machine_count"), BakedMachines.Num());

	TSharedPtr<FJsonObject> Fingerprints = MakeShared<FJsonObject>();
	Fingerprints->SetStringField(TEXT("source_topology"), Out.SourceTopologyFingerprint);
	Fingerprints->SetStringField(TEXT("authored_params_and_bindings"), Out.AuthoredParamsFingerprint);
	Fingerprints->SetStringField(TEXT("compiled_layout_and_mapping"), Out.CompiledLayoutFingerprint);
	Root->SetObjectField(TEXT("fingerprints"), Fingerprints);

	TSharedPtr<FJsonObject> Summary = MakeShared<FJsonObject>();
	Summary->SetNumberField(TEXT("source_nodes_exported"), NodesArr.Num());
	Summary->SetNumberField(TEXT("unique_mappings"), UniqueNodeMappings);
	Summary->SetNumberField(TEXT("missing_mappings"), MissingNodeMappings);
	Summary->SetNumberField(TEXT("ambiguous_mappings"), AmbiguousNodeMappings);
	Summary->SetNumberField(TEXT("runtime_only_unmapped_properties"), RuntimeOnlyUnmappedArr.Num());
	Summary->SetNumberField(TEXT("state_machines_exported"), MachinesArr.Num());
	Root->SetObjectField(TEXT("mapping_summary"), Summary);

	Root->SetArrayField(TEXT("nodes"), NodesArr);
	Root->SetArrayField(TEXT("state_machines"), MachinesArr);
	Root->SetArrayField(TEXT("runtime_only_unmapped_properties"), RuntimeOnlyUnmappedArr);
	if (Options.bIncludeFoldedPins)
	{
		Root->SetArrayField(TEXT("folded_pins"), FoldedPinsArr);
	}

	Out.Json = Root;
	Out.bSuccess = true;
	return Out;
}

FDiscoveredMeshInventory DiscoverMeshAnimInstances(USkeletalMeshComponent* Mesh)
{
	FDiscoveredMeshInventory Out;
	Out.MeshComponent = Mesh;
	if (!IsValid(Mesh))
	{
		return Out;
	}

	Out.ComponentPath = Mesh->GetPathName();
	Out.ComponentName = Mesh->GetName();
	Out.bRegistered = Mesh->IsRegistered();
	Out.bMeshParallelEvaluationActive = Mesh->IsRunningParallelEvaluation();

	if (!Out.bRegistered || Out.bMeshParallelEvaluationActive)
	{
		return Out;
	}

	struct FRawEntry
	{
		UAnimInstance* Anim = nullptr;
		FString Role;
		uint8 RoleCode = 0;
	};
	TArray<FRawEntry> RawEntries;
	TSet<const UAnimInstance*> Seen;

	if (UAnimInstance* Main = Mesh->GetAnimInstance())
	{
		if (IsValid(Main))
		{
			RawEntries.Add({ Main, TEXT("main"), 1 });
			Seen.Add(Main);
		}
	}

	const USkeletalMeshComponent* ConstMesh = Mesh;
	for (UAnimInstance* Linked : ConstMesh->GetLinkedAnimInstances())
	{
		if (IsValid(Linked) && !Seen.Contains(Linked))
		{
			RawEntries.Add({ Linked, TEXT("linked"), 2 });
			Seen.Add(Linked);
		}
	}

	if (UAnimInstance* Post = Mesh->GetPostProcessInstance())
	{
		if (IsValid(Post) && !Seen.Contains(Post))
		{
			RawEntries.Add({ Post, TEXT("postprocess"), 3 });
			Seen.Add(Post);
		}
	}

	FMonolithAnimBindingTracker& Tracker = FMonolithAnimBindingTracker::Get();
	bool bAnyCompileInProgress = FMonolithAnimBindingTracker::IsGlobalCompileInProgress();

	TArray<FMonolithAnimBindingTracker::FClassGenerationSnapshot> GenSnaps;
	TArray<FAttachmentFastKey> FastKeys;
	GenSnaps.Reserve(RawEntries.Num());
	FastKeys.Reserve(RawEntries.Num());

	for (const FRawEntry& Entry : RawEntries)
	{
		const UClass* AnimClass = Entry.Anim->GetClass();
		// O(1) cached on steady frames; recomputes layout hash only on first sight or after compile/reinstance.
		const FMonolithAnimBindingTracker::FClassGenerationSnapshot GenSnap =
			Tracker.ObserveClassGeneration(AnimClass);
		bAnyCompileInProgress = bAnyCompileInProgress || GenSnap.bCompileInProgress;

		FAttachmentFastKey Key;
		Key.RoleCode = Entry.RoleCode;
		Key.InstanceUniqueId = Entry.Anim->GetUniqueID();
		Key.ClassUniqueId = AnimClass ? AnimClass->GetUniqueID() : 0;
		Key.CompileGeneration = GenSnap.CompileGeneration;

		GenSnaps.Add(GenSnap);
		FastKeys.Add(Key);
	}

	// Fast path: when nothing is compiling and (Role, InstanceUniqueId, ClassUniqueId, CompileGeneration)
	// list is identical to the last observation on this mesh, reuse cached descriptors & signature directly.
	if (!bAnyCompileInProgress)
	{
		FMonolithAnimBindingTracker::FMeshAttachmentCacheResult CacheRes;
		if (Tracker.TryReuseMeshAttachmentCache(Mesh->GetWorld(), Mesh, FastKeys, CacheRes)
			&& CacheRes.CachedDescriptors.Num() == RawEntries.Num())
		{
			Out.Instances.Reserve(RawEntries.Num());
			for (int32 Idx = 0; Idx < RawEntries.Num(); ++Idx)
			{
				FDiscoveredMeshAnimInstance Item;
				Item.AnimInstance = RawEntries[Idx].Anim;
				Item.Descriptor = CacheRes.CachedDescriptors[Idx];
				Item.Descriptor.bParallelEvaluationActive = RawEntries[Idx].Anim->IsRunningParallelEvaluation();
				Item.Descriptor.bCompileInProgress = GenSnaps[Idx].bCompileInProgress;
				Out.Instances.Add(MoveTemp(Item));
			}
			Out.AttachmentSignature = CacheRes.AttachmentSignature;
			Out.AttachmentEpoch = CacheRes.AttachmentEpoch;
			Out.bAttachmentChangedSinceLastObserve = false;
			Out.bAttachmentCacheHit = true;
			return Out;
		}
	}

	// Slow path (first sight, linked rebind, or post-compile): rebuild provenance and attachment signature once.
	TMap<const UAnimInstance*, FParentLinkProvenance> ProvenanceMap;
	if (!bAnyCompileInProgress)
	{
		if (UAnimInstance* Main = Mesh->GetAnimInstance())
		{
			CollectLinkedProvenanceRecursive(Main, ProvenanceMap);
		}
	}

	TMap<FString, int32> ClassOrdinals;
	TArray<FAttachedAnimInstanceDescriptor> DescriptorsForHash;
	DescriptorsForHash.Reserve(RawEntries.Num());
	Out.Instances.Reserve(RawEntries.Num());

	for (int32 Idx = 0; Idx < RawEntries.Num(); ++Idx)
	{
		const FRawEntry& Entry = RawEntries[Idx];
		UAnimInstance* Anim = Entry.Anim;
		const UClass* AnimClass = Anim->GetClass();
		const FString ClassPath = AnimClass ? AnimClass->GetPathName() : FString();

		int32& Ordinal = ClassOrdinals.FindOrAdd(ClassPath);
		const int32 ThisOrdinal = Ordinal++;

		const FMonolithAnimBindingTracker::FClassGenerationSnapshot& GenSnap = GenSnaps[Idx];

		FDiscoveredMeshAnimInstance Item;
		Item.AnimInstance = Anim;
		Item.Descriptor.Role = Entry.Role;
		Item.Descriptor.InstancePath = Anim->GetPathName();
		Item.Descriptor.InstanceUniqueId = Anim->GetUniqueID();
		Item.Descriptor.ClassPath = ClassPath;
		Item.Descriptor.SourceBlueprintPath = (AnimClass && AnimClass->ClassGeneratedBy) ? AnimClass->ClassGeneratedBy->GetPathName() : FString();
		Item.Descriptor.CompileGeneration = GenSnap.CompileGeneration;
		Item.Descriptor.CompiledLayoutFingerprint = GenSnap.CompiledLayoutFingerprint;
		Item.Descriptor.InstanceOrdinalWithinClass = ThisOrdinal;
		Item.Descriptor.bParallelEvaluationActive = Anim->IsRunningParallelEvaluation();
		Item.Descriptor.bCompileInProgress = GenSnap.bCompileInProgress;

		if (const FParentLinkProvenance* Prov = ProvenanceMap.Find(Anim))
		{
			Item.Descriptor.ParentInstancePath = Prov->ParentInstancePath;
			Item.Descriptor.ParentNodeProperty = Prov->ParentNodeProperty;
			Item.Descriptor.ParentNodeGuid = Prov->ParentNodeGuid;
			Item.Descriptor.LinkKind = Prov->LinkKind;
			Item.Descriptor.LayerInterface = Prov->LayerInterface;
			Item.Descriptor.LayerName = Prov->LayerName;
			Item.Descriptor.DynamicLinkFunction = Prov->DynamicLinkFunction;
			Item.Descriptor.bParentProvenanceResolved = true;
		}

		DescriptorsForHash.Add(Item.Descriptor);
		Out.Instances.Add(MoveTemp(Item));
	}

	Out.AttachmentSignature = ComputeAttachmentSignatureFromDescriptors(Out.ComponentPath, DescriptorsForHash);
	if (!bAnyCompileInProgress)
	{
		const FMonolithAnimBindingTracker::FMeshEpochSnapshot EpochSnap =
			Tracker.CommitMeshAttachment(Mesh->GetWorld(), Mesh, FastKeys, DescriptorsForHash, Out.AttachmentSignature);
		Out.AttachmentEpoch = EpochSnap.AttachmentEpoch;
		Out.bAttachmentChangedSinceLastObserve = EpochSnap.bChangedSinceLastObserve;
	}
	Out.bAttachmentCacheHit = false;
	return Out;
}

TSharedPtr<FJsonObject> SerializeMeshInventory(
	const FDiscoveredMeshInventory& Inventory,
	bool bIncludeStateMachinesSummary)
{
	TSharedPtr<FJsonObject> MeshObj = MakeShared<FJsonObject>();
	MeshObj->SetStringField(TEXT("component_name"), Inventory.ComponentName);
	MeshObj->SetStringField(TEXT("component_path"), Inventory.ComponentPath);
	MeshObj->SetBoolField(TEXT("registered"), Inventory.bRegistered);
	MeshObj->SetBoolField(TEXT("parallel_evaluation_active"), Inventory.bMeshParallelEvaluationActive);

	if (!Inventory.bRegistered || Inventory.bMeshParallelEvaluationActive)
	{
		MeshObj->SetStringField(TEXT("status"), TEXT("parallel_evaluation_or_unregistered"));
		return MeshObj;
	}

	MeshObj->SetStringField(TEXT("status"), TEXT("available"));
	MeshObj->SetStringField(TEXT("attachment_signature"), Inventory.AttachmentSignature);
	MeshObj->SetNumberField(TEXT("attachment_epoch"), static_cast<double>(Inventory.AttachmentEpoch));
	MeshObj->SetBoolField(TEXT("attachment_changed_since_last_observe"), Inventory.bAttachmentChangedSinceLastObserve);
	MeshObj->SetBoolField(TEXT("attachment_cache_hit"), Inventory.bAttachmentCacheHit);
	MeshObj->SetNumberField(TEXT("instance_count"), Inventory.Instances.Num());

	// Report duplicate classes explicitly so callers know where class_path alone is ambiguous.
	TMap<FString, int32> ClassCounts;
	for (const FDiscoveredMeshAnimInstance& Item : Inventory.Instances)
	{
		++ClassCounts.FindOrAdd(Item.Descriptor.ClassPath);
	}
	TArray<TSharedPtr<FJsonValue>> DuplicateClassesArr;
	for (const TPair<FString, int32>& Pair : ClassCounts)
	{
		if (Pair.Value > 1)
		{
			TSharedPtr<FJsonObject> DObj = MakeShared<FJsonObject>();
			DObj->SetStringField(TEXT("class_path"), Pair.Key);
			DObj->SetNumberField(TEXT("count"), Pair.Value);
			DuplicateClassesArr.Add(MakeShared<FJsonValueObject>(DObj));
		}
	}
	MeshObj->SetArrayField(TEXT("duplicate_classes"), DuplicateClassesArr);

	TArray<TSharedPtr<FJsonValue>> InstArr;
	for (const FDiscoveredMeshAnimInstance& Item : Inventory.Instances)
	{
		const FAttachedAnimInstanceDescriptor& D = Item.Descriptor;
		TSharedPtr<FJsonObject> IObj = MakeShared<FJsonObject>();
		IObj->SetStringField(TEXT("role"), D.Role);
		IObj->SetStringField(TEXT("instance_path"), D.InstancePath);
		IObj->SetNumberField(TEXT("instance_unique_id"), static_cast<double>(D.InstanceUniqueId));
		IObj->SetStringField(TEXT("class_path"), D.ClassPath);
		IObj->SetStringField(TEXT("source_blueprint_path"), D.SourceBlueprintPath);
		IObj->SetNumberField(TEXT("compile_generation"), static_cast<double>(D.CompileGeneration));
		IObj->SetStringField(TEXT("compiled_layout_fingerprint"), D.CompiledLayoutFingerprint);
		IObj->SetNumberField(TEXT("instance_ordinal_within_class"), D.InstanceOrdinalWithinClass);
		IObj->SetBoolField(TEXT("parallel_evaluation_active"), D.bParallelEvaluationActive);
		IObj->SetBoolField(TEXT("compile_in_progress"), D.bCompileInProgress);

		if (D.bParentProvenanceResolved)
		{
			TSharedPtr<FJsonObject> ProvObj = MakeShared<FJsonObject>();
			ProvObj->SetStringField(TEXT("parent_instance_path"), D.ParentInstancePath);
			ProvObj->SetStringField(TEXT("parent_node_property"), D.ParentNodeProperty);
			ProvObj->SetStringField(TEXT("parent_node_guid"), D.ParentNodeGuid);
			ProvObj->SetStringField(TEXT("link_kind"), D.LinkKind);
			ProvObj->SetStringField(TEXT("layer_interface"), D.LayerInterface);
			ProvObj->SetStringField(TEXT("layer_name"), D.LayerName);
			ProvObj->SetStringField(TEXT("dynamic_link_function"), D.DynamicLinkFunction);
			IObj->SetObjectField(TEXT("parent_link"), ProvObj);
		}

		if (IsValid(Item.AnimInstance) && !D.bParallelEvaluationActive && !D.bCompileInProgress)
		{
			IObj->SetNumberField(TEXT("update_counter"), Item.AnimInstance->GetUpdateCounter().Get());
			if (bIncludeStateMachinesSummary)
			{
				TArray<TSharedPtr<FJsonValue>> MachinesArr;
				if (IAnimClassInterface* Interface = IAnimClassInterface::GetFromClass(Item.AnimInstance->GetClass()))
				{
					const TArray<FStructProperty*>& Props = Interface->GetAnimNodeProperties();
					const int32 ScanLimit = FMath::Min(Props.Num(), MaxScannedAnimNodeProperties);
					for (int32 ArrayPos = 0; ArrayPos < ScanLimit; ++ArrayPos)
					{
						const FStructProperty* Prop = Props[ArrayPos];
						if (!Prop || !Prop->Struct || !Prop->Struct->IsChildOf(FAnimNode_StateMachine::StaticStruct()))
						{
							continue;
						}
						FAnimNode_StateMachine* Machine = Prop->ContainerPtrToValuePtr<FAnimNode_StateMachine>(Item.AnimInstance);
						const FBakedAnimationStateMachine* Desc = Machine ? Item.AnimInstance->GetMachineDescription(Interface, Machine) : nullptr;
						TSharedPtr<FJsonObject> MObj = MakeShared<FJsonObject>();
						MObj->SetStringField(TEXT("node_property"), Prop->GetName());
						MObj->SetNumberField(TEXT("allocated_node_index"), PropertyArrayPosToAllocatedIndex(ArrayPos, Props.Num()));
						MObj->SetNumberField(TEXT("property_array_pos"), ArrayPos);
						MObj->SetNumberField(TEXT("baked_machine_index"), Machine ? Machine->StateMachineIndexInClass : INDEX_NONE);
						if (Desc)
						{
							const int32 CurIdx = Machine->GetCurrentState();
							MObj->SetStringField(TEXT("machine_name"), Desc->MachineName.ToString());
							MObj->SetNumberField(TEXT("current_state_index"), CurIdx);
							MObj->SetStringField(TEXT("current_state"), Desc->States.IsValidIndex(CurIdx) ? Desc->States[CurIdx].StateName.ToString() : FString());
							MObj->SetStringField(TEXT("status"), Desc->States.IsValidIndex(CurIdx) ? TEXT("available") : TEXT("current_state_uninitialized"));
						}
						else
						{
							MObj->SetStringField(TEXT("status"), TEXT("description_unavailable"));
						}
						MachinesArr.Add(MakeShared<FJsonValueObject>(MObj));
					}
				}
				IObj->SetNumberField(TEXT("machine_count"), MachinesArr.Num());
				IObj->SetArrayField(TEXT("state_machines"), MachinesArr);
			}
		}

		InstArr.Add(MakeShared<FJsonValueObject>(IObj));
	}
	MeshObj->SetArrayField(TEXT("instances"), InstArr);
	return MeshObj;
}
} // namespace MonolithAnimAdaptive
