#include "MonolithPIEAdaptiveAnimationProvider.h"
#include "MonolithAnimAdaptiveTypes.h"
#include "MonolithAnimBindingTracker.h"
#include "MonolithAnimCompiledMapping.h"
#include "MonolithPIEReadback.h"

#include "Animation/AnimClassInterface.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Animation/AnimNode_RelevantAssetPlayerBase.h"
#include "Animation/AnimNode_StateMachine.h"
#include "Animation/AnimNode_TransitionResult.h"
#include "Animation/AnimStateMachineTypes.h"
#include "Components/SkeletalMeshComponent.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Pawn.h"
#include "UObject/UnrealType.h"

namespace
{
	using namespace MonolithAnimAdaptive;

	FMonolithPIEAdaptiveAnimationProvider GAdaptiveProviderInstance;
	bool GAdaptiveProviderRegistered = false;

	bool ParseStringArrayField(
		const TSharedPtr<FJsonObject>& Obj,
		const TCHAR* Field,
		int32 MaxItems,
		int32 MaxLen,
		TArray<FString>& Out)
	{
		if (!Obj->HasField(Field))
		{
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		if (!Obj->TryGetArrayField(Field, Arr) || !Arr || Arr->Num() > MaxItems)
		{
			return false;
		}
		for (const TSharedPtr<FJsonValue>& Val : *Arr)
		{
			FString Text;
			if (!Val.IsValid() || Val->Type != EJson::String || !Val->TryGetString(Text) || Text.IsEmpty() || Text.Len() > MaxLen)
			{
				return false;
			}
			Out.Add(MoveTemp(Text));
		}
		return true;
	}

	bool ParseBoundedIntField(
		const TSharedPtr<FJsonObject>& Obj,
		const TCHAR* Field,
		int64 MinValue,
		int64 MaxValue,
		int64 DefaultValue,
		int64& OutValue)
	{
		OutValue = DefaultValue;
		if (!Obj->HasField(Field))
		{
			return true;
		}
		const TSharedPtr<FJsonValue> Val = Obj->TryGetField(Field);
		double Num = 0.0;
		if (!Val.IsValid() || Val->Type != EJson::Number || !Val->TryGetNumber(Num) || !FMath::IsFinite(Num)
			|| FMath::FloorToDouble(Num) != Num || Num < static_cast<double>(MinValue) || Num > static_cast<double>(MaxValue))
		{
			return false;
		}
		OutValue = static_cast<int64>(Num);
		return true;
	}

	bool ParseOptionalStringField(
		const TSharedPtr<FJsonObject>& Obj,
		const TCHAR* Field,
		int32 MaxLen,
		FString& OutValue)
	{
		OutValue.Reset();
		if (!Obj->HasField(Field))
		{
			return true;
		}
		const TSharedPtr<FJsonValue> Val = Obj->TryGetField(Field);
		if (!Val.IsValid() || Val->Type != EJson::String || !Val->TryGetString(OutValue) || OutValue.IsEmpty() || OutValue.Len() > MaxLen)
		{
			return false;
		}
		return true;
	}

	bool ParseOptionalBoolField(
		const TSharedPtr<FJsonObject>& Obj,
		const TCHAR* Field,
		bool DefaultValue,
		bool& OutValue)
	{
		OutValue = DefaultValue;
		if (!Obj->HasField(Field))
		{
			return true;
		}
		const TSharedPtr<FJsonValue> Val = Obj->TryGetField(Field);
		if (!Val.IsValid() || Val->Type != EJson::Boolean)
		{
			return false;
		}
		OutValue = Val->AsBool();
		return true;
	}

	struct FParsedInstanceOption
	{
		FInstanceSelectorSpec Selector;
		FString ExpectedClassLayoutFingerprint;
		int64 ExpectedCompileGeneration = -1;
		TArray<FString> StateMachines;
		int32 MaxMachines = 8;
		TArray<FString> PlayerProperties;
		bool bIncludeActivePlayers = true;
		int32 MaxActivePlayers = 8;
		TArray<FString> TransitionResultProperties;
		TArray<FString> Variables;
	};

	bool ParseInstanceOption(const TSharedPtr<FJsonObject>& Obj, FParsedInstanceOption& Out, FString& Error)
	{
		static const TSet<FString> AllowedKeys = {
			TEXT("alias"), TEXT("role"), TEXT("class_path"), TEXT("instance_path"),
			TEXT("parent_node_property"), TEXT("parent_node_guid"),
			TEXT("layer_interface"), TEXT("layer_name"), TEXT("instance_ordinal_within_class"),
			TEXT("expected_class_layout_fingerprint"), TEXT("expected_compile_generation"),
			TEXT("required"), TEXT("state_machines"), TEXT("max_machines"),
			TEXT("player_properties"), TEXT("include_active_players"), TEXT("max_active_players"),
			TEXT("transition_result_properties"), TEXT("variables")
		};
		for (const auto& Pair : Obj->Values)
		{
			if (!AllowedKeys.Contains(FString(*Pair.Key)))
			{
				Error = FString::Printf(TEXT("unknown instance option field: %s"), *FString(*Pair.Key));
				return false;
			}
		}

		if (!ParseOptionalStringField(Obj, TEXT("alias"), 64, Out.Selector.Alias) || Out.Selector.Alias.IsEmpty()
			|| Out.Selector.Alias.Contains(TEXT("/")) || Out.Selector.Alias.Contains(TEXT("~")))
		{
			Error = TEXT("instance alias is required (1..64 chars, no '/' or '~')");
			return false;
		}

		if (!ParseOptionalStringField(Obj, TEXT("role"), 32, Out.Selector.Role)
			|| (!Out.Selector.Role.IsEmpty() && Out.Selector.Role != TEXT("main") && Out.Selector.Role != TEXT("linked") && Out.Selector.Role != TEXT("postprocess")))
		{
			Error = TEXT("role must be main, linked, or postprocess");
			return false;
		}

		if (!ParseOptionalStringField(Obj, TEXT("class_path"), 512, Out.Selector.ClassPath)
			|| !ParseOptionalStringField(Obj, TEXT("instance_path"), 512, Out.Selector.InstancePath)
			|| !ParseOptionalStringField(Obj, TEXT("parent_node_property"), 256, Out.Selector.ParentNodeProperty)
			|| !ParseOptionalStringField(Obj, TEXT("parent_node_guid"), 64, Out.Selector.ParentNodeGuid)
			|| !ParseOptionalStringField(Obj, TEXT("layer_interface"), 512, Out.Selector.LayerInterface)
			|| !ParseOptionalStringField(Obj, TEXT("layer_name"), 256, Out.Selector.LayerName)
			|| !ParseOptionalStringField(Obj, TEXT("expected_class_layout_fingerprint"), 128, Out.ExpectedClassLayoutFingerprint))
		{
			Error = TEXT("invalid string selector or fingerprint in instance option");
			return false;
		}

		int64 Ordinal = INDEX_NONE;
		if (!ParseBoundedIntField(Obj, TEXT("instance_ordinal_within_class"), 0, 256, INDEX_NONE, Ordinal))
		{
			Error = TEXT("instance_ordinal_within_class must be an integer in [0,256]");
			return false;
		}
		Out.Selector.InstanceOrdinalWithinClass = static_cast<int32>(Ordinal);

		if (!Out.Selector.HasAnyFilter())
		{
			Error = TEXT("each instance option must specify at least one selector filter");
			return false;
		}

		if (!ParseBoundedIntField(Obj, TEXT("expected_compile_generation"), 0, 9007199254740991LL, -1, Out.ExpectedCompileGeneration))
		{
			Error = TEXT("expected_compile_generation must be a nonnegative integer");
			return false;
		}

		if (!ParseOptionalBoolField(Obj, TEXT("required"), true, Out.Selector.bRequired))
		{
			Error = TEXT("required must be bool");
			return false;
		}

		int64 MaxMachines = 8;
		int64 MaxActivePlayers = 8;
		if (!ParseStringArrayField(Obj, TEXT("state_machines"), MaxMachinesPerInstance, 256, Out.StateMachines)
			|| !ParseBoundedIntField(Obj, TEXT("max_machines"), 0, MaxMachinesPerInstance, 8, MaxMachines)
			|| !ParseStringArrayField(Obj, TEXT("player_properties"), MaxPlayersPerInstance, 256, Out.PlayerProperties)
			|| !ParseBoundedIntField(Obj, TEXT("max_active_players"), 0, 16, 8, MaxActivePlayers)
			|| !ParseStringArrayField(Obj, TEXT("transition_result_properties"), MaxTransitionsPerInstance, 256, Out.TransitionResultProperties)
			|| !ParseStringArrayField(Obj, TEXT("variables"), MaxVariablesPerInstance, 256, Out.Variables))
		{
			Error = TEXT("invalid state_machines, player_properties, transition_result_properties, or variables bounds");
			return false;
		}
		Out.MaxMachines = static_cast<int32>(MaxMachines);
		Out.MaxActivePlayers = static_cast<int32>(MaxActivePlayers);

		const bool DefaultIncludeActive = Out.PlayerProperties.IsEmpty();
		if (!ParseOptionalBoolField(Obj, TEXT("include_active_players"), DefaultIncludeActive, Out.bIncludeActivePlayers))
		{
			Error = TEXT("include_active_players must be bool");
			return false;
		}

		return true;
	}

	TSharedPtr<FJsonObject> MakeBoundaryEvent(const TCHAR* Kind, const FString& TargetAlias, const FString& Detail)
	{
		TSharedPtr<FJsonObject> Ev = MakeShared<FJsonObject>();
		Ev->SetStringField(TEXT("kind"), Kind);
		if (!TargetAlias.IsEmpty())
		{
			Ev->SetStringField(TEXT("alias"), TargetAlias);
		}
		Ev->SetStringField(TEXT("detail"), Detail);
		return Ev;
	}

	TSharedPtr<FJsonObject> ReadAssetPlayerRow(const FStructProperty* Property, UAnimInstance* Anim)
	{
		const FAnimNode_AssetPlayerRelevancyBase* Player = Property->ContainerPtrToValuePtr<FAnimNode_AssetPlayerRelevancyBase>(Anim);
		TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("node_property"), Property->GetName());
		Row->SetStringField(TEXT("node_type"), Property->Struct->GetPathName());
		Row->SetStringField(TEXT("status"), TEXT("available"));
		const UAnimationAsset* Asset = Player->GetAnimAsset();
		Row->SetStringField(TEXT("asset"), Asset ? Asset->GetPathName() : FString());
		SetFiniteNumberOrNull(Row, TEXT("cached_blend_weight"), Player->GetCachedBlendWeight());
		SetFiniteNumberOrNull(Row, TEXT("asset_time"), Player->GetCurrentAssetTime());
		Row->SetBoolField(TEXT("looping"), Player->IsLooping());
		return Row;
	}

	TSharedPtr<FJsonObject> SampleHealthyInstance(
		const FDiscoveredMeshAnimInstance& Discovered,
		const FParsedInstanceOption& Spec,
		bool bAllowActivePlayers)
	{
		UAnimInstance* Anim = Discovered.AnimInstance;
		const FAttachedAnimInstanceDescriptor& D = Discovered.Descriptor;

		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("status"), TEXT("available"));
		Out->SetStringField(TEXT("freshness"), TEXT("latest_completed_cache_not_frame_verified"));
		Out->SetStringField(TEXT("role"), D.Role);
		Out->SetStringField(TEXT("instance_path"), D.InstancePath);
		Out->SetStringField(TEXT("class_path"), D.ClassPath);
		Out->SetNumberField(TEXT("compile_generation"), static_cast<double>(D.CompileGeneration));
		Out->SetStringField(TEXT("compiled_layout_fingerprint"), D.CompiledLayoutFingerprint);
		Out->SetNumberField(TEXT("update_counter"), Anim->GetUpdateCounter().Get());
		if (D.bParentProvenanceResolved)
		{
			Out->SetStringField(TEXT("parent_node_property"), D.ParentNodeProperty);
			if (!D.LayerName.IsEmpty())
			{
				Out->SetStringField(TEXT("layer_name"), D.LayerName);
			}
		}

		// Per-instance variables (read ONLY on this matched instance, never broadcast).
		if (!Spec.Variables.IsEmpty())
		{
			TSharedPtr<FJsonObject> VarsByPath = MakeShared<FJsonObject>();
			for (const FString& VarPath : Spec.Variables)
			{
				VarsByPath->SetObjectField(VarPath, MonolithPIEReadback::Property(Anim, VarPath));
			}
			Out->SetObjectField(TEXT("variables"), VarsByPath);
		}

		// Active montage summary (same public API contract as runtime_animation).
		UAnimMontage* Montage = Anim->GetCurrentActiveMontage();
		TSharedPtr<FJsonObject> MontageRow = MakeShared<FJsonObject>();
		MontageRow->SetStringField(TEXT("status"), Montage ? TEXT("active") : TEXT("none"));
		if (Montage)
		{
			MontageRow->SetStringField(TEXT("asset"), Montage->GetPathName());
			SetFiniteNumberOrNull(MontageRow, TEXT("position"), Anim->Montage_GetPosition(Montage));
			SetFiniteNumberOrNull(MontageRow, TEXT("play_rate"), Anim->Montage_GetPlayRate(Montage));
		}
		Out->SetObjectField(TEXT("current_montage"), MontageRow);

		IAnimClassInterface* Interface = IAnimClassInterface::GetFromClass(Anim->GetClass());
		if (!Interface)
		{
			Out->SetStringField(TEXT("graph_status"), TEXT("anim_class_interface_unavailable"));
			return Out;
		}
		Out->SetStringField(TEXT("graph_status"), TEXT("supported_nodes_only"));

		const TArray<FStructProperty*>& AnimNodeProperties = Interface->GetAnimNodeProperties();
		const int32 ScanLimit = FMath::Min(AnimNodeProperties.Num(), MaxScannedAnimNodeProperties);
		TMap<FString, const FStructProperty*> PropByName;
		PropByName.Reserve(ScanLimit);
		for (int32 ArrayPos = 0; ArrayPos < ScanLimit; ++ArrayPos)
		{
			if (const FStructProperty* Prop = AnimNodeProperties[ArrayPos])
			{
				PropByName.Add(Prop->GetName(), Prop);
			}
		}

		// 1. Targeted state machines (keyed by machine_name for stable wait_until JSON Pointer paths!)
		TSharedPtr<FJsonObject> MachinesByName = MakeShared<FJsonObject>();
		int32 EmittedMachines = 0;
		bool bMachinesTruncated = false;
		const TSet<FString> RequestedMachineSet(Spec.StateMachines);

		for (int32 ArrayPos = 0; ArrayPos < ScanLimit; ++ArrayPos)
		{
			const FStructProperty* Prop = AnimNodeProperties[ArrayPos];
			if (!Prop || !Prop->Struct || !Prop->Struct->IsChildOf(FAnimNode_StateMachine::StaticStruct()))
			{
				continue;
			}
			FAnimNode_StateMachine* Machine = Prop->ContainerPtrToValuePtr<FAnimNode_StateMachine>(Anim);
			const FBakedAnimationStateMachine* Desc = Machine ? Anim->GetMachineDescription(Interface, Machine) : nullptr;
			const FString MachineName = Desc ? Desc->MachineName.ToString() : Prop->GetName();

			if (!RequestedMachineSet.IsEmpty() && !RequestedMachineSet.Contains(Prop->GetName()) && !RequestedMachineSet.Contains(MachineName))
			{
				continue;
			}
			if (EmittedMachines >= Spec.MaxMachines)
			{
				bMachinesTruncated = true;
				continue;
			}
			++EmittedMachines;

			TSharedPtr<FJsonObject> MRow = MakeShared<FJsonObject>();
			MRow->SetStringField(TEXT("node_property"), Prop->GetName());
			MRow->SetNumberField(TEXT("allocated_node_index"), PropertyArrayPosToAllocatedIndex(ArrayPos, AnimNodeProperties.Num()));
			MRow->SetNumberField(TEXT("baked_machine_index"), Machine ? Machine->StateMachineIndexInClass : INDEX_NONE);
			MRow->SetStringField(TEXT("machine"), MachineName);

			if (!Desc)
			{
				MRow->SetStringField(TEXT("status"), TEXT("description_unavailable"));
			}
			else
			{
				const int32 Current = Machine->GetCurrentState();
				MRow->SetNumberField(TEXT("current_state_index"), Current);
				if (!Desc->States.IsValidIndex(Current))
				{
					MRow->SetStringField(TEXT("status"), TEXT("current_state_uninitialized"));
				}
				else
				{
					MRow->SetStringField(TEXT("status"), TEXT("available"));
					MRow->SetStringField(TEXT("current_state"), Desc->States[Current].StateName.ToString());
					SetFiniteNumberOrNull(MRow, TEXT("current_state_elapsed"), Machine->GetCurrentStateElapsedTime());

					TArray<TSharedPtr<FJsonValue>> RelevantStates;
					const int32 StateLimit = FMath::Min(Desc->States.Num(), MaxScannedStatesPerMachine);
					MRow->SetBoolField(TEXT("state_scan_truncated"), Desc->States.Num() > MaxScannedStatesPerMachine);
					for (int32 SIdx = 0; SIdx < StateLimit; ++SIdx)
					{
						const double Weight = Machine->GetStateWeight(SIdx);
						if (!FMath::IsFinite(Weight) || (Weight <= 0.00001 && SIdx != Current))
						{
							continue;
						}
						TSharedPtr<FJsonObject> SObj = MakeShared<FJsonObject>();
						SObj->SetStringField(TEXT("name"), Desc->States[SIdx].StateName.ToString());
						SObj->SetNumberField(TEXT("index"), SIdx);
						SetFiniteNumberOrNull(SObj, TEXT("weight"), Weight);
						RelevantStates.Add(MakeShared<FJsonValueObject>(SObj));
						if (RelevantStates.Num() >= MaxRelevantStatesPerMachine)
						{
							MRow->SetBoolField(TEXT("states_truncated"), true);
							break;
						}
					}
					MRow->SetArrayField(TEXT("relevant_states"), RelevantStates);

					TArray<TSharedPtr<FJsonValue>> ActiveTransArr;
					for (int32 TIdx = 0; TIdx < FMath::Min(Desc->Transitions.Num(), 256); ++TIdx)
					{
						if (Machine->IsTransitionActive(TIdx))
						{
							ActiveTransArr.Add(MakeShared<FJsonValueNumber>(TIdx));
						}
					}
					MRow->SetArrayField(TEXT("active_transition_indices"), ActiveTransArr);
				}
			}

			// Avoid colliding keys if two machines somehow share a display name.
			const FString Key = MachinesByName->HasField(MachineName) ? Prop->GetName() : MachineName;
			MachinesByName->SetObjectField(Key, MRow);
		}
		Out->SetObjectField(TEXT("state_machines"), MachinesByName);
		Out->SetBoolField(TEXT("machines_truncated"), bMachinesTruncated);

		// 2. Targeted compiled player properties (resolved from NodeGuid in sampling plan)
		if (!Spec.PlayerProperties.IsEmpty())
		{
			TSharedPtr<FJsonObject> TargetedPlayers = MakeShared<FJsonObject>();
			for (const FString& PropName : Spec.PlayerProperties)
			{
				const FStructProperty* const* Found = PropByName.Find(PropName);
				if (!Found || !(*Found) || !(*Found)->Struct || !(*Found)->Struct->IsChildOf(FAnimNode_AssetPlayerRelevancyBase::StaticStruct()))
				{
					TSharedPtr<FJsonObject> MissingRow = MakeShared<FJsonObject>();
					MissingRow->SetStringField(TEXT("node_property"), PropName);
					MissingRow->SetStringField(TEXT("status"), TEXT("property_missing_or_type_mismatch"));
					TargetedPlayers->SetObjectField(PropName, MissingRow);
					continue;
				}
				TargetedPlayers->SetObjectField(PropName, ReadAssetPlayerRow(*Found, Anim));
			}
			Out->SetObjectField(TEXT("targeted_players"), TargetedPlayers);
		}

		// 3. Targeted compiled transition result properties (FAnimNode_TransitionResult::bCanEnterTransition)
		if (!Spec.TransitionResultProperties.IsEmpty())
		{
			TSharedPtr<FJsonObject> TransResults = MakeShared<FJsonObject>();
			for (const FString& PropName : Spec.TransitionResultProperties)
			{
				TSharedPtr<FJsonObject> TRow = MakeShared<FJsonObject>();
				TRow->SetStringField(TEXT("node_property"), PropName);
				const FStructProperty* const* Found = PropByName.Find(PropName);
				if (!Found || !(*Found) || !(*Found)->Struct || !(*Found)->Struct->IsChildOf(FAnimNode_TransitionResult::StaticStruct()))
				{
					TRow->SetStringField(TEXT("status"), TEXT("property_missing_or_type_mismatch"));
				}
				else
				{
					const FAnimNode_TransitionResult* Node = (*Found)->ContainerPtrToValuePtr<FAnimNode_TransitionResult>(Anim);
					TRow->SetStringField(TEXT("status"), TEXT("available"));
					TRow->SetBoolField(TEXT("can_enter_transition"), Node->bCanEnterTransition);
				}
				TransResults->SetObjectField(PropName, TRow);
			}
			Out->SetObjectField(TEXT("transition_results"), TransResults);
		}

		// 4. Optional active players (cached_blend_weight > 1e-5)
		if (bAllowActivePlayers && Spec.bIncludeActivePlayers && Spec.MaxActivePlayers > 0)
		{
			TArray<TSharedPtr<FJsonValue>> ActivePlayers;
			int32 TotalRelevant = 0;
			bool bPlayersTruncated = false;
			for (int32 ArrayPos = 0; ArrayPos < ScanLimit; ++ArrayPos)
			{
				const FStructProperty* Prop = AnimNodeProperties[ArrayPos];
				if (!Prop || !Prop->Struct || !Prop->Struct->IsChildOf(FAnimNode_AssetPlayerRelevancyBase::StaticStruct()))
				{
					continue;
				}
				const FAnimNode_AssetPlayerRelevancyBase* Player = Prop->ContainerPtrToValuePtr<FAnimNode_AssetPlayerRelevancyBase>(Anim);
				const double Weight = Player->GetCachedBlendWeight();
				if (!FMath::IsFinite(Weight) || Weight <= 0.00001)
				{
					continue;
				}
				++TotalRelevant;
				if (ActivePlayers.Num() >= Spec.MaxActivePlayers)
				{
					bPlayersTruncated = true;
					continue;
				}
				ActivePlayers.Add(MakeShared<FJsonValueObject>(ReadAssetPlayerRow(Prop, Anim)));
			}
			Out->SetArrayField(TEXT("active_players"), ActivePlayers);
			Out->SetNumberField(TEXT("relevant_player_count"), TotalRelevant);
			Out->SetBoolField(TEXT("players_truncated"), bPlayersTruncated);
		}

		return Out;
	}
} // namespace

FName FMonolithPIEAdaptiveAnimationProvider::GetProviderName() const
{
	return FName(MonolithAnimAdaptive::ProviderName);
}

FString FMonolithPIEAdaptiveAnimationProvider::GetSchemaVersion() const
{
	return FString(MonolithAnimAdaptive::ProviderSchemaVersion);
}

void FMonolithPIEAdaptiveAnimationProvider::Register()
{
	if (!GAdaptiveProviderRegistered)
	{
		IModularFeatures::Get().RegisterModularFeature(
			IMonolithPIEObservationProvider::FeatureName(),
			&GAdaptiveProviderInstance);
		GAdaptiveProviderRegistered = true;
	}
}

void FMonolithPIEAdaptiveAnimationProvider::Unregister()
{
	if (GAdaptiveProviderRegistered)
	{
		IModularFeatures::Get().UnregisterModularFeature(
			IMonolithPIEObservationProvider::FeatureName(),
			&GAdaptiveProviderInstance);
		GAdaptiveProviderRegistered = false;
	}
}

bool FMonolithPIEAdaptiveAnimationProvider::ValidateOptions(const TSharedPtr<FJsonObject>& Options, FString& Error) const
{
	using namespace MonolithAnimAdaptive;

	if (!Options.IsValid() || Options->Values.IsEmpty())
	{
		Error = TEXT("adaptive_animation requires an options object with 1..16 instances");
		return false;
	}

	static const TSet<FString> AllowedTopKeys = {
		TEXT("component_name"), TEXT("manifest_id"),
		TEXT("expected_attachment_signature"), TEXT("expected_attachment_epoch"),
		TEXT("on_stale"), TEXT("max_output_chars"),
		TEXT("instances"), TEXT("bones"), TEXT("sockets")
	};
	for (const auto& Pair : Options->Values)
	{
		if (!AllowedTopKeys.Contains(FString(*Pair.Key)))
		{
			Error = FString::Printf(TEXT("unknown adaptive_animation option: %s"), *FString(*Pair.Key));
			return false;
		}
	}

	FString ComponentName, ManifestId, ExpectedSig, OnStale;
	if (!ParseOptionalStringField(Options, TEXT("component_name"), 256, ComponentName)
		|| !ParseOptionalStringField(Options, TEXT("manifest_id"), 128, ManifestId)
		|| !ParseOptionalStringField(Options, TEXT("expected_attachment_signature"), 128, ExpectedSig)
		|| !ParseOptionalStringField(Options, TEXT("on_stale"), 32, OnStale))
	{
		Error = TEXT("invalid top-level string option");
		return false;
	}
	if (!OnStale.IsEmpty() && OnStale != TEXT("mark_stale") && OnStale != TEXT("omit_stale_values"))
	{
		Error = TEXT("on_stale must be 'mark_stale' or 'omit_stale_values'");
		return false;
	}

	int64 ExpectedEpoch = -1;
	int64 MaxOutputChars = DefaultProviderOutputBudgetChars;
	if (!ParseBoundedIntField(Options, TEXT("expected_attachment_epoch"), 0, 9007199254740991LL, -1, ExpectedEpoch)
		|| !ParseBoundedIntField(Options, TEXT("max_output_chars"), MinProviderOutputBudgetChars, MaxProviderOutputBudgetChars, DefaultProviderOutputBudgetChars, MaxOutputChars))
	{
		Error = TEXT("invalid expected_attachment_epoch or max_output_chars (must be in [1024,56000])");
		return false;
	}

	TArray<FString> Bones, Sockets;
	if (!ParseStringArrayField(Options, TEXT("bones"), MaxBonesOrSockets, 256, Bones)
		|| !ParseStringArrayField(Options, TEXT("sockets"), MaxBonesOrSockets, 256, Sockets))
	{
		Error = TEXT("invalid bones or sockets list (max 16 each)");
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* InstancesArr = nullptr;
	if (!Options->TryGetArrayField(TEXT("instances"), InstancesArr) || !InstancesArr
		|| InstancesArr->Num() < 1 || InstancesArr->Num() > MaxSelectedInstances)
	{
		Error = TEXT("instances must contain 1..16 selector objects");
		return false;
	}

	TSet<FString> SeenAliases;
	for (const TSharedPtr<FJsonValue>& Val : *InstancesArr)
	{
		if (!Val.IsValid() || Val->Type != EJson::Object)
		{
			Error = TEXT("each instances entry must be an object");
			return false;
		}
		FParsedInstanceOption Parsed;
		if (!ParseInstanceOption(Val->AsObject(), Parsed, Error))
		{
			return false;
		}
		if (SeenAliases.Contains(Parsed.Selector.Alias))
		{
			Error = FString::Printf(TEXT("duplicate instance alias: %s"), *Parsed.Selector.Alias);
			return false;
		}
		SeenAliases.Add(Parsed.Selector.Alias);
	}

	return true;
}

TSharedPtr<FJsonObject> FMonolithPIEAdaptiveAnimationProvider::Observe(const FMonolithPIEObservationContext& Context)
{
	using namespace MonolithAnimAdaptive;

	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetStringField(TEXT("schema"), ProviderSchemaVersion);
	Out->SetStringField(TEXT("read_phase"), Context.ReadPhase);
	Out->SetStringField(TEXT("engine_frame"), LexToString(Context.EngineFrame));

	if (!IsInGameThread() || !IsValid(Context.Pawn) || !Context.Options.IsValid())
	{
		Out->SetStringField(TEXT("status"), TEXT("invalid_context"));
		Out->SetBoolField(TEXT("binding_healthy"), false);
		return Out;
	}

	FString ComponentName, ManifestId, ExpectedSig, OnStale;
	ParseOptionalStringField(Context.Options, TEXT("component_name"), 256, ComponentName);
	ParseOptionalStringField(Context.Options, TEXT("manifest_id"), 128, ManifestId);
	ParseOptionalStringField(Context.Options, TEXT("expected_attachment_signature"), 128, ExpectedSig);
	ParseOptionalStringField(Context.Options, TEXT("on_stale"), 32, OnStale);
	if (OnStale.IsEmpty())
	{
		OnStale = TEXT("mark_stale");
	}

	int64 ExpectedEpoch = -1;
	int64 MaxOutputChars = DefaultProviderOutputBudgetChars;
	ParseBoundedIntField(Context.Options, TEXT("expected_attachment_epoch"), 0, 9007199254740991LL, -1, ExpectedEpoch);
	ParseBoundedIntField(Context.Options, TEXT("max_output_chars"), MinProviderOutputBudgetChars, MaxProviderOutputBudgetChars, DefaultProviderOutputBudgetChars, MaxOutputChars);

	if (!ManifestId.IsEmpty())
	{
		Out->SetStringField(TEXT("manifest_id"), ManifestId);
	}

	// Refuse compiled layout/node reads BEFORE touching mesh AnimClasses if Blueprint compilation or reinstancing is actively running.
	const bool bGlobalCompileInProgress = FMonolithAnimBindingTracker::IsGlobalCompileInProgress();
	if (bGlobalCompileInProgress)
	{
		Out->SetStringField(TEXT("status"), TEXT("compile_in_progress"));
		Out->SetBoolField(TEXT("binding_healthy"), false);
		TArray<TSharedPtr<FJsonValue>> BoundaryEvents;
		BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
			TEXT("compile_in_progress"), FString(), TEXT("Live Blueprint compile/reinstancing in progress; refusing compiled layout/node reads"))));
		Out->SetArrayField(TEXT("boundary_events"), BoundaryEvents);
		return Out;
	}

	// Select SkeletalMeshComponent strictly (never guess arbitrary first when multiple exist and component_name omitted).
	TArray<USkeletalMeshComponent*> AllMeshes;
	Context.Pawn->GetComponents(AllMeshes);
	TArray<USkeletalMeshComponent*> MatchingMeshes;
	for (USkeletalMeshComponent* Mesh : AllMeshes)
	{
		if (!IsValid(Mesh))
		{
			continue;
		}
		if (ComponentName.IsEmpty() || Mesh->GetName() == ComponentName)
		{
			MatchingMeshes.Add(Mesh);
		}
	}

	if (MatchingMeshes.Num() != 1)
	{
		Out->SetStringField(TEXT("status"), MatchingMeshes.IsEmpty() ? TEXT("mesh_not_available") : TEXT("mesh_ambiguous_specify_component_name"));
		Out->SetNumberField(TEXT("matching_mesh_count"), MatchingMeshes.Num());
		Out->SetBoolField(TEXT("binding_healthy"), false);
		return Out;
	}

	USkeletalMeshComponent* TargetMesh = MatchingMeshes[0];
	const FDiscoveredMeshInventory Inventory = DiscoverMeshAnimInstances(TargetMesh);
	Out->SetStringField(TEXT("component_name"), Inventory.ComponentName);
	Out->SetStringField(TEXT("component_path"), Inventory.ComponentPath);

	if (!Inventory.bRegistered || Inventory.bMeshParallelEvaluationActive)
	{
		Out->SetStringField(TEXT("status"), TEXT("parallel_evaluation_or_unregistered"));
		Out->SetBoolField(TEXT("binding_healthy"), false);
		return Out;
	}

	Out->SetStringField(TEXT("status"), TEXT("available"));
	Out->SetStringField(TEXT("attachment_signature"), Inventory.AttachmentSignature);
	Out->SetNumberField(TEXT("attachment_epoch"), static_cast<double>(Inventory.AttachmentEpoch));
	Out->SetBoolField(TEXT("attachment_cache_hit"), Inventory.bAttachmentCacheHit);
	Out->SetNumberField(TEXT("instance_inventory_count"), Inventory.Instances.Num());

	TArray<FAttachedAnimInstanceDescriptor> Descriptors;
	Descriptors.Reserve(Inventory.Instances.Num());
	for (const FDiscoveredMeshAnimInstance& Item : Inventory.Instances)
	{
		Descriptors.Add(Item.Descriptor);
	}

	TArray<TSharedPtr<FJsonValue>> BoundaryEvents;
	TArray<TSharedPtr<FJsonValue>> BudgetOmissions;
	bool bBindingHealthy = true;
	int32 StaleCount = 0;

	if (Inventory.bAttachmentChangedSinceLastObserve)
	{
		BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
			TEXT("attachment_changed"), FString(), TEXT("Mesh attached AnimInstance signature changed since previous observation"))));
	}
	if (!ExpectedSig.IsEmpty() && ExpectedSig != Inventory.AttachmentSignature)
	{
		bBindingHealthy = false;
		BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
			TEXT("attachment_signature_mismatch"), FString(), TEXT("Live attachment_signature differs from expected_attachment_signature"))));
	}
	if (ExpectedEpoch >= 0 && static_cast<uint64>(ExpectedEpoch) != Inventory.AttachmentEpoch)
	{
		bBindingHealthy = false;
		BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
			TEXT("attachment_epoch_mismatch"), FString(), TEXT("Live attachment_epoch differs from expected_attachment_epoch"))));
	}

	const TArray<TSharedPtr<FJsonValue>>* InstancesArr = nullptr;
	Context.Options->TryGetArrayField(TEXT("instances"), InstancesArr);

	TSharedPtr<FJsonObject> InstancesByAlias = MakeShared<FJsonObject>();
	int32 SelectedCount = 0;
	int32 RunningChars = 512; // Reserve envelope overhead
	bool bBudgetTruncated = false;

	if (InstancesArr)
	{
		for (const TSharedPtr<FJsonValue>& Val : *InstancesArr)
		{
			FParsedInstanceOption Spec;
			FString IgnoreErr;
			if (!Val.IsValid() || Val->Type != EJson::Object || !ParseInstanceOption(Val->AsObject(), Spec, IgnoreErr))
			{
				continue;
			}

			const FSelectorMatchResult Match = MatchInstanceSelector(Descriptors, Spec.Selector);
			if (Match.Status != ESelectorMatchStatus::Unique)
			{
				TSharedPtr<FJsonObject> FailRow = MakeShared<FJsonObject>();
				FailRow->SetStringField(TEXT("status"), LexToString(Match.Status));
				FailRow->SetNumberField(TEXT("candidate_count"), Match.CandidateIndices.Num());
				FailRow->SetBoolField(TEXT("required"), Spec.Selector.bRequired);
				if (Match.Status == ESelectorMatchStatus::Ambiguous)
				{
					TArray<TSharedPtr<FJsonValue>> CandArr;
					for (int32 CIdx : Match.CandidateIndices)
					{
						CandArr.Add(MakeShared<FJsonValueString>(Inventory.Instances[CIdx].Descriptor.InstancePath));
					}
					FailRow->SetArrayField(TEXT("candidates"), CandArr);
				}
				InstancesByAlias->SetObjectField(Spec.Selector.Alias, FailRow);
				if (Spec.Selector.bRequired)
				{
					bBindingHealthy = false;
					++StaleCount;
				}
				BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
					Match.Status == ESelectorMatchStatus::Ambiguous ? TEXT("instance_ambiguous") : TEXT("instance_missing"),
					Spec.Selector.Alias,
					FString::Printf(TEXT("Selector match status=%s candidates=%d"), LexToString(Match.Status), Match.CandidateIndices.Num()))));
				continue;
			}

			++SelectedCount;
			const FDiscoveredMeshAnimInstance& Matched = Inventory.Instances[Match.MatchedIndex];
			const FAttachedAnimInstanceDescriptor& D = Matched.Descriptor;

			if (D.bParallelEvaluationActive || !IsValid(Matched.AnimInstance))
			{
				TSharedPtr<FJsonObject> SkipRow = MakeShared<FJsonObject>();
				SkipRow->SetStringField(TEXT("status"), TEXT("parallel_read_skipped"));
				SkipRow->SetStringField(TEXT("role"), D.Role);
				SkipRow->SetStringField(TEXT("instance_path"), D.InstancePath);
				SkipRow->SetStringField(TEXT("class_path"), D.ClassPath);
				InstancesByAlias->SetObjectField(Spec.Selector.Alias, SkipRow);
				BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
					TEXT("parallel_read_skipped"), Spec.Selector.Alias, TEXT("Instance running parallel evaluation"))));
				continue;
			}

			// Evaluate staleness BEFORE reading any compiled node indices or generated properties!
			FBindingStalenessCheckInput StaleIn;
			StaleIn.bCompileInProgress = bGlobalCompileInProgress || D.bCompileInProgress;
			StaleIn.ExpectedAttachmentSignature = ExpectedSig;
			StaleIn.ActualAttachmentSignature = Inventory.AttachmentSignature;
			StaleIn.ExpectedAttachmentEpoch = ExpectedEpoch;
			StaleIn.ActualAttachmentEpoch = Inventory.AttachmentEpoch;
			StaleIn.ExpectedClassLayoutFingerprint = Spec.ExpectedClassLayoutFingerprint;
			StaleIn.ActualClassLayoutFingerprint = D.CompiledLayoutFingerprint;
			StaleIn.ExpectedCompileGeneration = Spec.ExpectedCompileGeneration;
			StaleIn.ActualCompileGeneration = D.CompileGeneration;

			const FBindingStalenessCheckResult StaleOut = EvaluateBindingStaleness(StaleIn);
			if (StaleOut.bStale)
			{
				bBindingHealthy = false;
				++StaleCount;
				TSharedPtr<FJsonObject> StaleRow = MakeShared<FJsonObject>();
				StaleRow->SetStringField(TEXT("status"), TEXT("stale_binding"));
				StaleRow->SetStringField(TEXT("stale_reason"), StaleOut.PrimaryReason);
				TArray<TSharedPtr<FJsonValue>> ReasonsArr;
				for (const FString& R : StaleOut.Reasons)
				{
					ReasonsArr.Add(MakeShared<FJsonValueString>(R));
				}
				StaleRow->SetArrayField(TEXT("stale_reasons"), ReasonsArr);
				StaleRow->SetStringField(TEXT("role"), D.Role);
				StaleRow->SetStringField(TEXT("instance_path"), D.InstancePath);
				StaleRow->SetStringField(TEXT("class_path"), D.ClassPath);
				StaleRow->SetNumberField(TEXT("compile_generation"), static_cast<double>(D.CompileGeneration));
				StaleRow->SetStringField(TEXT("compiled_layout_fingerprint"), D.CompiledLayoutFingerprint);
				StaleRow->SetStringField(TEXT("note"), TEXT("Compiled node/property reads withheld because binding is stale; rebuild mapping/plan."));
				InstancesByAlias->SetObjectField(Spec.Selector.Alias, StaleRow);
				BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
					TEXT("mapping_stale"), Spec.Selector.Alias, StaleOut.PrimaryReason)));
				continue;
			}

			// Budget-aware sampling for healthy instance.
			TSharedPtr<FJsonObject> InstRow = SampleHealthyInstance(Matched, Spec, /*bAllowActivePlayers=*/true);
			int32 RowLen = EncodeCompactJson(InstRow).Len();
			if (RunningChars + RowLen > MaxOutputChars && Spec.bIncludeActivePlayers)
			{
				// Retry without optional active_players before dropping an instance.
				InstRow = SampleHealthyInstance(Matched, Spec, /*bAllowActivePlayers=*/false);
				RowLen = EncodeCompactJson(InstRow).Len();
				bBudgetTruncated = true;
				BudgetOmissions.Add(MakeShared<FJsonValueString>(Spec.Selector.Alias + TEXT(".active_players")));
			}

			if (RunningChars + RowLen > MaxOutputChars)
			{
				bBudgetTruncated = true;
				TSharedPtr<FJsonObject> OmittedRow = MakeShared<FJsonObject>();
				OmittedRow->SetStringField(TEXT("status"), TEXT("budget_omitted"));
				OmittedRow->SetStringField(TEXT("role"), D.Role);
				OmittedRow->SetStringField(TEXT("instance_path"), D.InstancePath);
				OmittedRow->SetBoolField(TEXT("required"), Spec.Selector.bRequired);
				InstancesByAlias->SetObjectField(Spec.Selector.Alias, OmittedRow);
				BudgetOmissions.Add(MakeShared<FJsonValueString>(Spec.Selector.Alias));
				if (Spec.Selector.bRequired)
				{
					bBindingHealthy = false;
				}
				BoundaryEvents.Add(MakeShared<FJsonValueObject>(MakeBoundaryEvent(
					TEXT("budget_omitted"), Spec.Selector.Alias, TEXT("Exceeded provider max_output_chars soft budget"))));
				continue;
			}

			RunningChars += RowLen + Spec.Selector.Alias.Len() + 8;
			InstancesByAlias->SetObjectField(Spec.Selector.Alias, InstRow);
		}
	}

	Out->SetBoolField(TEXT("binding_healthy"), bBindingHealthy);
	Out->SetNumberField(TEXT("stale_count"), StaleCount);
	Out->SetNumberField(TEXT("selected_instance_count"), SelectedCount);
	Out->SetObjectField(TEXT("instances"), InstancesByAlias);

	// Optional bone/socket transforms (budget-guarded)
	TArray<FString> Bones, Sockets;
	ParseStringArrayField(Context.Options, TEXT("bones"), MaxBonesOrSockets, 256, Bones);
	ParseStringArrayField(Context.Options, TEXT("sockets"), MaxBonesOrSockets, 256, Sockets);
	if (!Bones.IsEmpty() || !Sockets.IsEmpty())
	{
		TArray<TSharedPtr<FJsonValue>> Transforms;
		auto ReadTransforms = [&](const TCHAR* Kind, const TArray<FString>& Names, bool bIsBone)
		{
			for (const FString& Name : Names)
			{
				TSharedPtr<FJsonObject> Val = MakeShared<FJsonObject>();
				Val->SetStringField(TEXT("kind"), Kind);
				Val->SetStringField(TEXT("name"), Name);
				const bool bExists = bIsBone ? (TargetMesh->GetBoneIndex(FName(*Name)) != INDEX_NONE) : TargetMesh->DoesSocketExist(FName(*Name));
				Val->SetStringField(TEXT("status"), bExists ? TEXT("latest_cached_pose_not_frame_verified") : TEXT("not_available"));
				if (bExists)
				{
					const FTransform T = TargetMesh->GetSocketTransform(FName(*Name), RTS_World);
					Val->SetObjectField(TEXT("location_world"), MakeVectorJson(T.GetLocation()));
					const FQuat Q = T.GetRotation();
					TSharedPtr<FJsonObject> Rot = MakeShared<FJsonObject>();
					SetFiniteNumberOrNull(Rot, TEXT("x"), Q.X);
					SetFiniteNumberOrNull(Rot, TEXT("y"), Q.Y);
					SetFiniteNumberOrNull(Rot, TEXT("z"), Q.Z);
					SetFiniteNumberOrNull(Rot, TEXT("w"), Q.W);
					Val->SetObjectField(TEXT("rotation_world_quaternion"), Rot);
				}
				const int32 ItemLen = EncodeCompactJson(Val).Len();
				if (RunningChars + ItemLen > MaxOutputChars)
				{
					bBudgetTruncated = true;
					BudgetOmissions.Add(MakeShared<FJsonValueString>(FString::Printf(TEXT("%s:%s"), Kind, *Name)));
					break;
				}
				RunningChars += ItemLen + 2;
				Transforms.Add(MakeShared<FJsonValueObject>(Val));
			}
		};
		ReadTransforms(TEXT("bones"), Bones, true);
		ReadTransforms(TEXT("sockets"), Sockets, false);
		Out->SetArrayField(TEXT("transforms"), Transforms);
	}

	Out->SetBoolField(TEXT("budget_truncated"), bBudgetTruncated);
	if (!BudgetOmissions.IsEmpty())
	{
		Out->SetArrayField(TEXT("budget_omissions"), BudgetOmissions);
	}
	if (!BoundaryEvents.IsEmpty())
	{
		Out->SetArrayField(TEXT("boundary_events"), BoundaryEvents);
	}
	Out->SetNumberField(TEXT("budget_limit_tchars"), static_cast<double>(MaxOutputChars));
	return Out;
}
