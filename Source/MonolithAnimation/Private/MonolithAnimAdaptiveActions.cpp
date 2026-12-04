#include "MonolithAnimAdaptiveActions.h"
#include "MonolithAnimAdaptiveTypes.h"
#include "MonolithAnimBindingTracker.h"
#include "MonolithAnimCompiledMapping.h"
#include "MonolithPIEAdaptiveAnimationProvider.h"
#include "MonolithParamSchema.h"

#include "Animation/AnimBlueprint.h"
#include "Animation/AnimBlueprintGeneratedClass.h"
#include "Animation/AnimNode_RelevantAssetPlayerBase.h"
#include "Animation/AnimNode_StateMachine.h"
#include "Animation/AnimNode_TransitionResult.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "HAL/PlatformProcess.h"
#include "Misc/EngineVersion.h"
#include "Misc/Paths.h"

namespace
{
	using namespace MonolithAnimAdaptive;

	TArray<TSharedPtr<FJsonValue>> MakeStringArray(std::initializer_list<const TCHAR*> Items)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const TCHAR* Item : Items)
		{
			Out.Add(MakeShared<FJsonValueString>(Item));
		}
		return Out;
	}

	struct FExactMeshLookupResult
	{
		bool bSuccess = false;
		FString Error;
		UWorld* World = nullptr;
		AActor* Actor = nullptr;
		USkeletalMeshComponent* Mesh = nullptr;
		int32 PIEInstance = INDEX_NONE;
	};

	FExactMeshLookupResult FindExactPIEMesh(const TSharedPtr<FJsonObject>& Params)
	{
		FExactMeshLookupResult Out;
		if (!IsInGameThread())
		{
			Out.Error = TEXT("game_thread_required");
			return Out;
		}

		FString WorldPath, ActorSelector, ComponentName;
		Params->TryGetStringField(TEXT("world_path"), WorldPath);
		Params->TryGetStringField(TEXT("actor"), ActorSelector);
		if (ActorSelector.IsEmpty())
		{
			Params->TryGetStringField(TEXT("pawn_path"), ActorSelector);
		}
		Params->TryGetStringField(TEXT("component_name"), ComponentName);

		if (WorldPath.IsEmpty() || ActorSelector.IsEmpty() || ComponentName.IsEmpty())
		{
			Out.Error = TEXT("world_path, actor (or pawn_path), and component_name are all required for unambiguous PIE binding");
			return Out;
		}

		if (!GEngine)
		{
			Out.Error = TEXT("GEngine unavailable");
			return Out;
		}

		int32 WorldMatches = 0;
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* W = Context.World();
			if (Context.WorldType == EWorldType::PIE && IsValid(W) && !W->bIsTearingDown && W->GetPathName() == WorldPath)
			{
				++WorldMatches;
				Out.World = W;
				Out.PIEInstance = Context.PIEInstance;
			}
		}
		if (WorldMatches != 1 || !Out.World)
		{
			Out.Error = FString::Printf(TEXT("Exact PIE world missing or ambiguous (matches=%d): %s"), WorldMatches, *WorldPath);
			return Out;
		}

		int32 ActorMatches = 0;
		for (TActorIterator<AActor> It(Out.World); It; ++It)
		{
			AActor* Candidate = *It;
			if (!IsValid(Candidate))
			{
				continue;
			}
			if (Candidate->GetPathName() == ActorSelector || Candidate->GetName() == ActorSelector || Candidate->GetActorLabel() == ActorSelector)
			{
				++ActorMatches;
				Out.Actor = Candidate;
			}
		}
		if (ActorMatches != 1 || !Out.Actor)
		{
			Out.Error = FString::Printf(TEXT("Exact actor missing or ambiguous (matches=%d): %s"), ActorMatches, *ActorSelector);
			return Out;
		}

		TArray<USkeletalMeshComponent*> Meshes;
		Out.Actor->GetComponents(Meshes);
		int32 MeshMatches = 0;
		for (USkeletalMeshComponent* MC : Meshes)
		{
			if (IsValid(MC) && MC->GetName() == ComponentName)
			{
				++MeshMatches;
				Out.Mesh = MC;
			}
		}
		if (MeshMatches != 1 || !Out.Mesh)
		{
			Out.Error = FString::Printf(TEXT("Exact SkeletalMeshComponent missing or ambiguous (matches=%d): %s"), MeshMatches, *ComponentName);
			return Out;
		}

		Out.bSuccess = true;
		return Out;
	}

	bool ParseSelectorObjectFromPlan(const TSharedPtr<FJsonObject>& Obj, FInstanceSelectorSpec& Out, FString& OutError)
	{
		if (!Obj.IsValid())
		{
			OutError = TEXT("selector must be an object");
			return false;
		}
		Obj->TryGetStringField(TEXT("alias"), Out.Alias);
		Obj->TryGetStringField(TEXT("role"), Out.Role);
		Obj->TryGetStringField(TEXT("class_path"), Out.ClassPath);
		Obj->TryGetStringField(TEXT("instance_path"), Out.InstancePath);
		Obj->TryGetStringField(TEXT("parent_node_property"), Out.ParentNodeProperty);
		Obj->TryGetStringField(TEXT("parent_node_guid"), Out.ParentNodeGuid);
		Obj->TryGetStringField(TEXT("layer_interface"), Out.LayerInterface);
		Obj->TryGetStringField(TEXT("layer_name"), Out.LayerName);
		double Ord = -1.0;
		if (Obj->TryGetNumberField(TEXT("instance_ordinal_within_class"), Ord) && FMath::IsFinite(Ord) && Ord >= 0.0)
		{
			Out.InstanceOrdinalWithinClass = static_cast<int32>(Ord);
		}
		bool bReq = true;
		if (Obj->TryGetBoolField(TEXT("required"), bReq))
		{
			Out.bRequired = bReq;
		}

		if (Out.Alias.IsEmpty() || Out.Alias.Len() > 64 || Out.Alias.Contains(TEXT("/")) || Out.Alias.Contains(TEXT("~")))
		{
			OutError = TEXT("each plan target requires an alias (1..64 chars, no '/' or '~')");
			return false;
		}
		if (!Out.HasAnyFilter())
		{
			OutError = FString::Printf(TEXT("plan target '%s' must specify at least one selector filter"), *Out.Alias);
			return false;
		}
		return true;
	}

	int32 EstimateInstanceFrameTChars(
		int32 MachineCount,
		int32 TargetedPlayerCount,
		int32 TransitionResultCount,
		int32 VariableCount,
		bool bIncludeActivePlayers,
		int32 MaxActivePlayers)
	{
		// Conservative compact-JSON estimate per selected instance so pre-flight rejects oversized plans cleanly.
		int32 Estimate = 420; // instance envelope + fingerprints + montage
		Estimate += MachineCount * 380;
		Estimate += TargetedPlayerCount * 260;
		Estimate += TransitionResultCount * 110;
		Estimate += VariableCount * 140;
		if (bIncludeActivePlayers)
		{
			Estimate += MaxActivePlayers * 260;
		}
		return Estimate;
	}
} // namespace

void FMonolithAnimAdaptiveActions::RegisterActions(FMonolithToolRegistry& Registry)
{
	Registry.RegisterAction(
		NamespaceName,
		TEXT("adaptive_capabilities"),
		TEXT("Read Monolith adaptive PIE animation observation capabilities, schema versions, provider name ('adaptive_animation'), limits, and change-driven compile/attachment cache counters. Strictly read-only."),
		FMonolithActionHandler::CreateStatic(&HandleCapabilities),
		FParamSchemaBuilder().Build(),
		TEXT("AdaptivePIE"));
	Registry.SetActionAnnotations(
		NamespaceName,
		TEXT("adaptive_capabilities"),
		/*bReadOnly=*/true,
		/*bDestructive=*/false,
		/*bIdempotent=*/true,
		TEXT("Adaptive Animation Observation Capabilities"));

	Registry.RegisterAction(
		NamespaceName,
		TEXT("get_abp_compiled_mapping"),
		TEXT("Read-only extraction of UE5.8 FAnimBlueprintDebugData source-GUID to compiled property/index, state/transition (preserving StateAlias 1-to-N), and dual source/compiled fingerprints for any UAnimBlueprint or UAnimBlueprintGeneratedClass. Never compiles or mutates assets."),
		FMonolithActionHandler::CreateStatic(&HandleGetCompiledMapping),
		FParamSchemaBuilder()
			.RequiredAssetPath(TEXT("asset_path"), TEXT("UAnimBlueprint asset path (/Game/.../ABP) or generated class path (/Game/.../ABP.ABP_C)."))
			.Optional(TEXT("include_hierarchy"), TEXT("boolean"), TEXT("Walk parent UAnimBlueprintGeneratedClass hierarchy for inherited nodes (default true)."), TEXT("true"))
			.Optional(TEXT("include_folded_pins"), TEXT("boolean"), TEXT("Include GraphPinToFoldedPropertyMap entries (default false)."), TEXT("false"))
			.Optional(TEXT("node_guid"), TEXT("string"), TEXT("Optional NodeGuid filter (DigitsWithHyphens) to return only one node."))
			.Optional(TEXT("graph_path"), TEXT("string"), TEXT("Optional full graph_path or graph name filter."))
			.Optional(TEXT("node_class_filter"), TEXT("string"), TEXT("Optional substring filter on source editor node class name."))
			.Build(),
		TEXT("AdaptivePIE"));
	Registry.SetActionAnnotations(
		NamespaceName,
		TEXT("get_abp_compiled_mapping"),
		/*bReadOnly=*/true,
		/*bDestructive=*/false,
		/*bIdempotent=*/true,
		TEXT("Get AnimBlueprint Compiled Mapping"));

	Registry.RegisterAction(
		NamespaceName,
		TEXT("list_pie_anim_instances"),
		TEXT("Read-only discovery of live PIE SkeletalMeshComponent main, linked, and post-process UAnimInstances with parent LinkedAnimLayer/LinkedAnimGraph provenance, duplicate-class disambiguation, compile generation, cached layout fingerprint, and attachment epoch. Never evaluates anim graphs."),
		FMonolithActionHandler::CreateStatic(&HandleListPIEAnimInstances),
		FParamSchemaBuilder()
			.Optional(TEXT("world_path"), TEXT("string"), TEXT("Optional exact PIE UWorld path; when set, requires unique match with no fallback."))
			.Optional(TEXT("actor"), TEXT("string"), TEXT("Optional exact actor path, name, or label filter."))
			.Optional(TEXT("component_name"), TEXT("string"), TEXT("Optional exact SkeletalMeshComponent name filter."))
			.Optional(TEXT("include_state_machines"), TEXT("boolean"), TEXT("Include lightweight state machine summary per attached instance (default true)."), TEXT("true"))
			.Build(),
		TEXT("AdaptivePIE"));
	Registry.SetActionAnnotations(
		NamespaceName,
		TEXT("list_pie_anim_instances"),
		/*bReadOnly=*/true,
		/*bDestructive=*/false,
		/*bIdempotent=*/true,
		TEXT("List Live PIE AnimInstances"));

	Registry.RegisterAction(
		NamespaceName,
		TEXT("build_pie_sampling_plan"),
		TEXT("Compile use-case instance/NodeGuid/state/transition/variable targets against live PIE inventory and UE5.8 compiled debug mapping into a separated static structure_manifest + budgeted provider_options for MonolithPIE's 'adaptive_animation' provider, rejecting missing/ambiguous/oversized required items before PIE input."),
		FMonolithActionHandler::CreateStatic(&HandleBuildSamplingPlan),
		FParamSchemaBuilder()
			.Required(TEXT("world_path"), TEXT("string"), TEXT("Exact live PIE UWorld path from pie.list_targets or animation.list_pie_anim_instances."))
			.Required(TEXT("actor"), TEXT("string"), TEXT("Exact pawn/actor path, name, or label."))
			.Required(TEXT("component_name"), TEXT("string"), TEXT("Exact SkeletalMeshComponent name."))
			.Required(TEXT("targets"), TEXT("array"), TEXT("1..16 use-case target specs: {alias, role/class_path/instance_path/parent_node_property/layer_name, required, state_machines[], player_node_guids[], transition_node_guids[], variables[], include_active_players, max_active_players}."))
			.Optional(TEXT("bones"), TEXT("array"), TEXT("Optional up to 16 bone names."))
			.Optional(TEXT("sockets"), TEXT("array"), TEXT("Optional up to 16 socket names."))
			.Optional(TEXT("max_output_chars"), TEXT("number"), TEXT("Per-frame provider soft TCHAR budget in [1024,56000] (default 48000, safely under MonolithPIE 65536 limit)."), TEXT("48000"))
			.Optional(TEXT("on_stale"), TEXT("string"), TEXT("Stale policy for provider_options: mark_stale (default) or omit_stale_values."), TEXT("mark_stale"))
			.Build(),
		TEXT("AdaptivePIE"));
	Registry.SetActionAnnotations(
		NamespaceName,
		TEXT("build_pie_sampling_plan"),
		/*bReadOnly=*/true,
		/*bDestructive=*/false,
		/*bIdempotent=*/true,
		TEXT("Build PIE Animation Sampling Plan"));
}

FMonolithActionResult FMonolithAnimAdaptiveActions::HandleCapabilities(const TSharedPtr<FJsonObject>&)
{
	if (!IsInGameThread())
	{
		return FMonolithActionResult::Error(TEXT("game_thread_required"));
	}

	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetStringField(TEXT("schema"), CapabilitiesSchemaVersion);
	Out->SetStringField(TEXT("namespace"), NamespaceName);
	Out->SetStringField(TEXT("provider_name"), ProviderName);
	Out->SetStringField(TEXT("provider_schema"), ProviderSchemaVersion);
	Out->SetStringField(TEXT("structure_manifest_schema"), StructureManifestSchema);
	Out->SetStringField(TEXT("sampling_plan_schema"), SamplingPlanSchema);
	Out->SetNumberField(TEXT("process_id"), static_cast<double>(FPlatformProcess::GetCurrentProcessId()));
	Out->SetStringField(TEXT("engine_version"), FEngineVersion::Current().ToString());
	Out->SetStringField(TEXT("project_file"), FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath()));

	Out->SetArrayField(TEXT("available"), MakeStringArray({
		TEXT("source_guid_to_compiled_property_mapping"),
		TEXT("state_machine_and_alias_1_to_n_mapping"),
		TEXT("dual_source_and_compiled_fingerprints"),
		TEXT("change_driven_layout_and_attachment_caching"),
		TEXT("live_pie_main_linked_postprocess_inventory"),
		TEXT("duplicate_class_linked_provenance_disambiguation"),
		TEXT("compile_generation_and_attachment_epoch_tracking"),
		TEXT("stale_binding_read_withholding"),
		TEXT("budgeted_per_instance_sampling_plan"),
		TEXT("modular_pie_observation_provider_adaptive_animation"),
		TEXT("monolith_pie_stale_boundary_events"),
		TEXT("monolith_pie_record_size_limit_marker")
	}));

	Out->SetArrayField(TEXT("not_available_boundaries"), MakeStringArray({
		TEXT("forced_animation_graph_evaluation"),
		TEXT("embedded_blendspace_graph_per_sample_weights"),
		TEXT("business_verdict_inference"),
		TEXT("pie_lifecycle_or_input_injection")
	}));

	TSharedPtr<FJsonObject> Limits = MakeShared<FJsonObject>();
	Limits->SetNumberField(TEXT("shared_pie_max_row_chars"), SharedPieMaxRowChars);
	Limits->SetNumberField(TEXT("shared_pie_max_provider_options_chars"), SharedPieMaxProviderOptionsChars);
	Limits->SetNumberField(TEXT("default_provider_output_budget_chars"), DefaultProviderOutputBudgetChars);
	Limits->SetNumberField(TEXT("max_provider_output_budget_chars"), MaxProviderOutputBudgetChars);
	Limits->SetNumberField(TEXT("max_selected_instances"), MaxSelectedInstances);
	Limits->SetNumberField(TEXT("max_variables_per_instance"), MaxVariablesPerInstance);
	Out->SetObjectField(TEXT("limits"), Limits);

	const FMonolithAnimBindingTracker& Tracker = FMonolithAnimBindingTracker::Get();
	TSharedPtr<FJsonObject> TrackerObj = MakeShared<FJsonObject>();
	TrackerObj->SetBoolField(TEXT("any_compile_in_progress"), Tracker.IsAnyCompileInProgress());
	TrackerObj->SetNumberField(TEXT("tracked_class_count"), Tracker.GetTrackedClassCount());
	TrackerObj->SetNumberField(TEXT("tracked_mesh_count"), Tracker.GetTrackedMeshCount());
	TrackerObj->SetNumberField(TEXT("layout_recompute_count"), static_cast<double>(Tracker.GetLayoutRecomputeCount()));
	TrackerObj->SetNumberField(TEXT("global_pre_compile_events"), static_cast<double>(Tracker.GetGlobalPreCompileEventCounter()));
	TrackerObj->SetNumberField(TEXT("global_compile_events"), static_cast<double>(Tracker.GetGlobalCompileEventCounter()));
	TrackerObj->SetNumberField(TEXT("global_reinstance_events"), static_cast<double>(Tracker.GetGlobalReinstanceEventCounter()));
	Out->SetObjectField(TEXT("tracker"), TrackerObj);

	return FMonolithActionResult::Success(Out);
}

FMonolithActionResult FMonolithAnimAdaptiveActions::HandleGetCompiledMapping(const TSharedPtr<FJsonObject>& Params)
{
	if (!IsInGameThread())
	{
		return FMonolithActionResult::Error(TEXT("game_thread_required"));
	}
	if (!Params.IsValid())
	{
		return FMonolithActionResult::Error(TEXT("params required"), -32602);
	}

	FString AssetPath;
	if (!Params->TryGetStringField(TEXT("asset_path"), AssetPath) || AssetPath.IsEmpty())
	{
		return FMonolithActionResult::Error(TEXT("asset_path is required"), -32602);
	}

	UAnimBlueprint* AnimBP = nullptr;
	UAnimBlueprintGeneratedClass* AnimClass = nullptr;
	FString ResolveError;
	if (!ResolveAnimBlueprintAndClass(AssetPath, AnimBP, AnimClass, ResolveError))
	{
		return FMonolithActionResult::Error(ResolveError);
	}

	FCompiledMappingQueryOptions QueryOptions;
	Params->TryGetBoolField(TEXT("include_hierarchy"), QueryOptions.bIncludeHierarchy);
	Params->TryGetBoolField(TEXT("include_folded_pins"), QueryOptions.bIncludeFoldedPins);
	Params->TryGetStringField(TEXT("node_guid"), QueryOptions.FilterNodeGuid);
	Params->TryGetStringField(TEXT("graph_path"), QueryOptions.FilterGraphPath);
	Params->TryGetStringField(TEXT("node_class_filter"), QueryOptions.FilterNodeClass);

	const FCompiledMappingResult Result = ExtractCompiledMapping(AnimBP, AnimClass, QueryOptions);
	if (!Result.bSuccess)
	{
		return FMonolithActionResult::Error(Result.Error);
	}
	return FMonolithActionResult::Success(Result.Json);
}

FMonolithActionResult FMonolithAnimAdaptiveActions::HandleListPIEAnimInstances(const TSharedPtr<FJsonObject>& Params)
{
	if (!IsInGameThread())
	{
		return FMonolithActionResult::Error(TEXT("game_thread_required"));
	}
	if (!GEngine)
	{
		return FMonolithActionResult::Error(TEXT("GEngine unavailable"));
	}

	FString WorldFilter, ActorFilter, ComponentFilter;
	bool bIncludeMachines = true;
	if (Params.IsValid())
	{
		Params->TryGetStringField(TEXT("world_path"), WorldFilter);
		Params->TryGetStringField(TEXT("actor"), ActorFilter);
		Params->TryGetStringField(TEXT("component_name"), ComponentFilter);
		Params->TryGetBoolField(TEXT("include_state_machines"), bIncludeMachines);
	}

	TArray<const FWorldContext*> MatchingWorlds;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		UWorld* W = Context.World();
		if (Context.WorldType != EWorldType::PIE || !IsValid(W) || W->bIsTearingDown)
		{
			continue;
		}
		if (!WorldFilter.IsEmpty() && W->GetPathName() != WorldFilter)
		{
			continue;
		}
		MatchingWorlds.Add(&Context);
	}

	if (!WorldFilter.IsEmpty() && MatchingWorlds.Num() != 1)
	{
		return FMonolithActionResult::Error(FString::Printf(
			TEXT("Exact PIE world missing or ambiguous (matches=%d): %s"), MatchingWorlds.Num(), *WorldFilter));
	}

	TArray<TSharedPtr<FJsonValue>> WorldsArr;
	for (const FWorldContext* Context : MatchingWorlds)
	{
		UWorld* W = Context->World();
		TSharedPtr<FJsonObject> WObj = MakeShared<FJsonObject>();
		WObj->SetStringField(TEXT("world_path"), W->GetPathName());
		WObj->SetNumberField(TEXT("PIE_instance"), Context->PIEInstance);
		WObj->SetNumberField(TEXT("net_mode"), static_cast<int32>(W->GetNetMode()));
		SetFiniteNumberOrNull(WObj, TEXT("world_time"), W->GetTimeSeconds());

		TArray<TSharedPtr<FJsonValue>> ActorsArr;
		for (TActorIterator<AActor> It(W); It; ++It)
		{
			AActor* Actor = *It;
			if (!IsValid(Actor))
			{
				continue;
			}
			if (ActorFilter.IsEmpty())
			{
				if (!Cast<APawn>(Actor))
				{
					continue;
				}
			}
			else if (Actor->GetPathName() != ActorFilter && Actor->GetName() != ActorFilter && Actor->GetActorLabel() != ActorFilter)
			{
				continue;
			}

			TArray<USkeletalMeshComponent*> Meshes;
			Actor->GetComponents(Meshes);
			TArray<TSharedPtr<FJsonValue>> MeshesArr;
			for (USkeletalMeshComponent* MC : Meshes)
			{
				if (!IsValid(MC))
				{
					continue;
				}
				if (!ComponentFilter.IsEmpty() && MC->GetName() != ComponentFilter)
				{
					continue;
				}
				const FDiscoveredMeshInventory Inv = DiscoverMeshAnimInstances(MC);
				MeshesArr.Add(MakeShared<FJsonValueObject>(SerializeMeshInventory(Inv, bIncludeMachines)));
			}

			if (!MeshesArr.IsEmpty() || !ActorFilter.IsEmpty())
			{
				TSharedPtr<FJsonObject> AObj = MakeShared<FJsonObject>();
				AObj->SetStringField(TEXT("actor_path"), Actor->GetPathName());
				AObj->SetStringField(TEXT("actor_name"), Actor->GetName());
				AObj->SetStringField(TEXT("actor_label"), Actor->GetActorLabel());
				AObj->SetStringField(TEXT("actor_class"), Actor->GetClass()->GetPathName());
				AObj->SetNumberField(TEXT("local_role"), static_cast<int32>(Actor->GetLocalRole()));
				AObj->SetArrayField(TEXT("meshes"), MeshesArr);
				ActorsArr.Add(MakeShared<FJsonValueObject>(AObj));
			}
		}

		WObj->SetArrayField(TEXT("actors"), ActorsArr);
		WorldsArr.Add(MakeShared<FJsonValueObject>(WObj));
	}

	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("schema"), CapabilitiesSchemaVersion);
	Root->SetStringField(TEXT("engine_frame"), LexToString(GFrameCounter));
	Root->SetBoolField(TEXT("any_compile_in_progress"), FMonolithAnimBindingTracker::Get().IsAnyCompileInProgress());
	Root->SetArrayField(TEXT("worlds"), WorldsArr);
	return FMonolithActionResult::Success(Root);
}

FMonolithActionResult FMonolithAnimAdaptiveActions::HandleBuildSamplingPlan(const TSharedPtr<FJsonObject>& Params)
{
	if (!IsInGameThread())
	{
		return FMonolithActionResult::Error(TEXT("game_thread_required"));
	}
	if (!Params.IsValid())
	{
		return FMonolithActionResult::Error(TEXT("params required"), -32602);
	}

	const FExactMeshLookupResult Lookup = FindExactPIEMesh(Params);
	if (!Lookup.bSuccess)
	{
		return FMonolithActionResult::Error(Lookup.Error, -32602);
	}

	const TArray<TSharedPtr<FJsonValue>>* TargetsArr = nullptr;
	if (!Params->TryGetArrayField(TEXT("targets"), TargetsArr) || !TargetsArr
		|| TargetsArr->Num() < 1 || TargetsArr->Num() > MaxSelectedInstances)
	{
		return FMonolithActionResult::Error(TEXT("targets must be an array of 1..16 use-case instance target objects"), -32602);
	}

	double RawMaxChars = DefaultProviderOutputBudgetChars;
	if (Params->TryGetNumberField(TEXT("max_output_chars"), RawMaxChars))
	{
		if (!FMath::IsFinite(RawMaxChars) || RawMaxChars < MinProviderOutputBudgetChars || RawMaxChars > MaxProviderOutputBudgetChars)
		{
			return FMonolithActionResult::Error(TEXT("max_output_chars must be in [1024,56000]"), -32602);
		}
	}
	const int32 MaxOutputChars = static_cast<int32>(RawMaxChars);

	FString OnStale = TEXT("mark_stale");
	Params->TryGetStringField(TEXT("on_stale"), OnStale);
	if (OnStale != TEXT("mark_stale") && OnStale != TEXT("omit_stale_values"))
	{
		return FMonolithActionResult::Error(TEXT("on_stale must be 'mark_stale' or 'omit_stale_values'"), -32602);
	}

	const FDiscoveredMeshInventory Inventory = DiscoverMeshAnimInstances(Lookup.Mesh);
	if (!Inventory.bRegistered || Inventory.bMeshParallelEvaluationActive)
	{
		return FMonolithActionResult::Error(TEXT("Target SkeletalMeshComponent is unregistered or running parallel evaluation; retry at safe GT boundary"));
	}

	TArray<FAttachedAnimInstanceDescriptor> Descriptors;
	Descriptors.Reserve(Inventory.Instances.Num());
	for (const FDiscoveredMeshAnimInstance& Item : Inventory.Instances)
	{
		Descriptors.Add(Item.Descriptor);
	}

	TArray<TSharedPtr<FJsonValue>> ProviderInstancesArr;
	TArray<TSharedPtr<FJsonValue>> RejectionsArr;
	TArray<TSharedPtr<FJsonValue>> OmissionsArr;
	TArray<TSharedPtr<FJsonValue>> WaitUntilHelpersArr;
	TSharedPtr<FJsonObject> StructureManifestsByClass = MakeShared<FJsonObject>();
	TMap<FString, FCompiledMappingResult> CachedMappingsByClass;

	TSet<FString> SeenAliases;
	int32 EstimatedFrameChars = 640; // Top-level envelope
	bool bAdmitted = true;

	for (const TSharedPtr<FJsonValue>& Val : *TargetsArr)
	{
		if (!Val.IsValid() || Val->Type != EJson::Object)
		{
			return FMonolithActionResult::Error(TEXT("each targets item must be an object"), -32602);
		}
		const TSharedPtr<FJsonObject> SpecObj = Val->AsObject();

		FInstanceSelectorSpec Selector;
		FString SelErr;
		if (!ParseSelectorObjectFromPlan(SpecObj, Selector, SelErr))
		{
			return FMonolithActionResult::Error(SelErr, -32602);
		}
		if (SeenAliases.Contains(Selector.Alias))
		{
			return FMonolithActionResult::Error(FString::Printf(TEXT("duplicate target alias: %s"), *Selector.Alias), -32602);
		}
		SeenAliases.Add(Selector.Alias);

		const FSelectorMatchResult Match = MatchInstanceSelector(Descriptors, Selector);
		if (Match.Status != ESelectorMatchStatus::Unique)
		{
			TSharedPtr<FJsonObject> Rej = MakeShared<FJsonObject>();
			Rej->SetStringField(TEXT("alias"), Selector.Alias);
			Rej->SetStringField(TEXT("reason"), LexToString(Match.Status));
			Rej->SetNumberField(TEXT("candidate_count"), Match.CandidateIndices.Num());
			Rej->SetBoolField(TEXT("required"), Selector.bRequired);
			if (Match.Status == ESelectorMatchStatus::Ambiguous)
			{
				TArray<TSharedPtr<FJsonValue>> Cands;
				for (int32 CIdx : Match.CandidateIndices)
				{
					const FAttachedAnimInstanceDescriptor& Cand = Inventory.Instances[CIdx].Descriptor;
					TSharedPtr<FJsonObject> CObj = MakeShared<FJsonObject>();
					CObj->SetStringField(TEXT("instance_path"), Cand.InstancePath);
					CObj->SetStringField(TEXT("role"), Cand.Role);
					CObj->SetStringField(TEXT("parent_node_property"), Cand.ParentNodeProperty);
					CObj->SetNumberField(TEXT("instance_ordinal_within_class"), Cand.InstanceOrdinalWithinClass);
					Cands.Add(MakeShared<FJsonValueObject>(CObj));
				}
				Rej->SetArrayField(TEXT("candidates"), Cands);
			}
			if (Selector.bRequired)
			{
				bAdmitted = false;
				RejectionsArr.Add(MakeShared<FJsonValueObject>(Rej));
			}
			else
			{
				OmissionsArr.Add(MakeShared<FJsonValueObject>(Rej));
			}
			continue;
		}

		const FDiscoveredMeshAnimInstance& Matched = Inventory.Instances[Match.MatchedIndex];
		const FAttachedAnimInstanceDescriptor& D = Matched.Descriptor;

		// Extract (and cache per class) UE5.8 compiled debug mapping for this live AnimInstance's class.
		FCompiledMappingResult* Mapping = CachedMappingsByClass.Find(D.ClassPath);
		if (!Mapping)
		{
			UAnimBlueprint* ABP = nullptr;
			UAnimBlueprintGeneratedClass* AnimClass = Cast<UAnimBlueprintGeneratedClass>(Matched.AnimInstance ? Matched.AnimInstance->GetClass() : nullptr);
			if (AnimClass)
			{
				ABP = Cast<UAnimBlueprint>(AnimClass->ClassGeneratedBy);
			}
			FCompiledMappingQueryOptions MapOpts;
			MapOpts.bIncludeHierarchy = true;
			MapOpts.bIncludeFoldedPins = false;
			FCompiledMappingResult Extracted;
			if (AnimClass)
			{
				Extracted = ExtractCompiledMapping(ABP, AnimClass, MapOpts);
			}
			else
			{
				Extracted.bSuccess = false;
				Extracted.Error = TEXT("instance class is not UAnimBlueprintGeneratedClass");
			}
			Mapping = &CachedMappingsByClass.Add(D.ClassPath, MoveTemp(Extracted));
			if (Mapping->bSuccess && Mapping->Json.IsValid())
			{
				StructureManifestsByClass->SetObjectField(D.ClassPath, Mapping->Json);
			}
		}

		// Build per-instance provider_options entry using exact resolved identifiers (never guessing suffixes).
		TSharedPtr<FJsonObject> ProvInst = MakeShared<FJsonObject>();
		ProvInst->SetStringField(TEXT("alias"), Selector.Alias);
		ProvInst->SetStringField(TEXT("role"), D.Role);
		ProvInst->SetStringField(TEXT("class_path"), D.ClassPath);
		if (D.bParentProvenanceResolved && !D.ParentNodeProperty.IsEmpty())
		{
			ProvInst->SetStringField(TEXT("parent_node_property"), D.ParentNodeProperty);
		}
		else
		{
			ProvInst->SetNumberField(TEXT("instance_ordinal_within_class"), D.InstanceOrdinalWithinClass);
		}
		ProvInst->SetStringField(TEXT("expected_class_layout_fingerprint"), D.CompiledLayoutFingerprint);
		ProvInst->SetNumberField(TEXT("expected_compile_generation"), static_cast<double>(D.CompileGeneration));
		ProvInst->SetBoolField(TEXT("required"), Selector.bRequired);

		// Resolve requested player_node_guids -> compiled FAnimNode_AssetPlayerRelevancyBase node_property
		TArray<FString> ResolvedPlayerProps;
		const TArray<TSharedPtr<FJsonValue>>* ReqPlayerGuids = nullptr;
		if (SpecObj->TryGetArrayField(TEXT("player_node_guids"), ReqPlayerGuids) && ReqPlayerGuids)
		{
			const UAnimBlueprintGeneratedClass* AnimClass = Cast<UAnimBlueprintGeneratedClass>(Matched.AnimInstance ? Matched.AnimInstance->GetClass() : nullptr);
			const TArray<FStructProperty*>* Props = AnimClass ? &AnimClass->GetAnimNodeProperties() : nullptr;
			for (const TSharedPtr<FJsonValue>& GVal : *ReqPlayerGuids)
			{
				FString GuidStr;
				if (!GVal.IsValid() || !GVal->TryGetString(GuidStr) || GuidStr.IsEmpty())
				{
					continue;
				}
				FGuid ParsedGuid;
				bool bResolved = false;
				FString FailReason = TEXT("debug_mapping_unavailable");
#if WITH_EDITORONLY_DATA
				if (AnimClass && Props && FGuid::Parse(GuidStr, ParsedGuid))
				{
					UAnimBlueprintGeneratedClass* MutableClass = const_cast<UAnimBlueprintGeneratedClass*>(AnimClass);
					const int32 ArrayPos = MutableClass->GetNodeIndexFromGuid(ParsedGuid, EPropertySearchMode::Hierarchy);
					if (Props->IsValidIndex(ArrayPos) && (*Props)[ArrayPos] && (*Props)[ArrayPos]->Struct)
					{
						if ((*Props)[ArrayPos]->Struct->IsChildOf(FAnimNode_AssetPlayerRelevancyBase::StaticStruct()))
						{
							ResolvedPlayerProps.AddUnique((*Props)[ArrayPos]->GetName());
							bResolved = true;
						}
						else
						{
							FailReason = TEXT("resolved_node_not_asset_player");
						}
					}
					else
					{
						FailReason = TEXT("player_node_guid_missing_in_debug_data");
					}
				}
				else
				{
					FailReason = TEXT("invalid_guid_or_non_abp_class");
				}
#endif
				if (!bResolved)
				{
					TSharedPtr<FJsonObject> Rej = MakeShared<FJsonObject>();
					Rej->SetStringField(TEXT("alias"), Selector.Alias);
					Rej->SetStringField(TEXT("node_guid"), GuidStr);
					Rej->SetStringField(TEXT("reason"), FailReason);
					if (Selector.bRequired)
					{
						bAdmitted = false;
						RejectionsArr.Add(MakeShared<FJsonValueObject>(Rej));
					}
					else
					{
						OmissionsArr.Add(MakeShared<FJsonValueObject>(Rej));
					}
				}
			}
		}

		// Resolve requested transition_node_guids -> compiled FAnimNode_TransitionResult node_properties (preserving 1-to-N alias!)
		TArray<FString> ResolvedTransProps;
		const TArray<TSharedPtr<FJsonValue>>* ReqTransGuids = nullptr;
		if (SpecObj->TryGetArrayField(TEXT("transition_node_guids"), ReqTransGuids) && ReqTransGuids)
		{
			for (const TSharedPtr<FJsonValue>& GVal : *ReqTransGuids)
			{
				FString GuidStr;
				if (!GVal.IsValid() || !GVal->TryGetString(GuidStr) || GuidStr.IsEmpty())
				{
					continue;
				}
				int32 FoundPropsForGuid = 0;
				if (Mapping && Mapping->bSuccess && Mapping->Json.IsValid())
				{
					const TArray<TSharedPtr<FJsonValue>>* Machines = nullptr;
					if (Mapping->Json->TryGetArrayField(TEXT("state_machines"), Machines) && Machines)
					{
						for (const TSharedPtr<FJsonValue>& MVal : *Machines)
						{
							const TArray<TSharedPtr<FJsonValue>>* Transitions = nullptr;
							if (!MVal.IsValid() || MVal->Type != EJson::Object || !MVal->AsObject()->TryGetArrayField(TEXT("transitions"), Transitions) || !Transitions)
							{
								continue;
							}
							for (const TSharedPtr<FJsonValue>& TVal : *Transitions)
							{
								if (!TVal.IsValid() || TVal->Type != EJson::Object)
								{
									continue;
								}
								FString TGuid;
								if (!TVal->AsObject()->TryGetStringField(TEXT("transition_guid"), TGuid) || !TGuid.Equals(GuidStr, ESearchCase::IgnoreCase))
								{
									continue;
								}
								const TArray<TSharedPtr<FJsonValue>>* BakedArr = nullptr;
								if (TVal->AsObject()->TryGetArrayField(TEXT("baked_transitions"), BakedArr) && BakedArr)
								{
									for (const TSharedPtr<FJsonValue>& BVal : *BakedArr)
									{
										const TArray<TSharedPtr<FJsonValue>>* RulesArr = nullptr;
										if (!BVal.IsValid() || BVal->Type != EJson::Object || !BVal->AsObject()->TryGetArrayField(TEXT("exit_rules"), RulesArr) || !RulesArr)
										{
											continue;
										}
										for (const TSharedPtr<FJsonValue>& RVal : *RulesArr)
										{
											FString PropName;
											if (RVal.IsValid() && RVal->Type == EJson::Object && RVal->AsObject()->TryGetStringField(TEXT("node_property"), PropName) && !PropName.IsEmpty())
											{
												ResolvedTransProps.AddUnique(PropName);
												++FoundPropsForGuid;
											}
										}
									}
								}
							}
						}
					}
				}
				if (FoundPropsForGuid == 0)
				{
					TSharedPtr<FJsonObject> Rej = MakeShared<FJsonObject>();
					Rej->SetStringField(TEXT("alias"), Selector.Alias);
					Rej->SetStringField(TEXT("transition_guid"), GuidStr);
					Rej->SetStringField(TEXT("reason"), TEXT("transition_guid_missing_or_no_delegate_property"));
					if (Selector.bRequired)
					{
						bAdmitted = false;
						RejectionsArr.Add(MakeShared<FJsonValueObject>(Rej));
					}
					else
					{
						OmissionsArr.Add(MakeShared<FJsonValueObject>(Rej));
					}
				}
			}
		}

		// Copy use-case state_machines & variables (no hardcoded names)
		TArray<TSharedPtr<FJsonValue>> MachinesList;
		const TArray<TSharedPtr<FJsonValue>>* ReqMachines = nullptr;
		if (SpecObj->TryGetArrayField(TEXT("state_machines"), ReqMachines) && ReqMachines)
		{
			for (const TSharedPtr<FJsonValue>& MV : *ReqMachines)
			{
				FString MName;
				if (MV.IsValid() && MV->TryGetString(MName) && !MName.IsEmpty())
				{
					MachinesList.Add(MakeShared<FJsonValueString>(MName));
					TSharedPtr<FJsonObject> Helper = MakeShared<FJsonObject>();
					Helper->SetStringField(TEXT("alias"), Selector.Alias);
					Helper->SetStringField(TEXT("machine"), MName);
					Helper->SetStringField(TEXT("current_state_pointer"),
						FString::Printf(TEXT("/endpoints/0/providers/0/data/instances/%s/state_machines/%s/current_state"), *Selector.Alias, *MName));
					WaitUntilHelpersArr.Add(MakeShared<FJsonValueObject>(Helper));
				}
			}
			ProvInst->SetArrayField(TEXT("state_machines"), MachinesList);
		}

		if (!ResolvedPlayerProps.IsEmpty())
		{
			TArray<TSharedPtr<FJsonValue>> PArr;
			for (const FString& P : ResolvedPlayerProps)
			{
				PArr.Add(MakeShared<FJsonValueString>(P));
			}
			ProvInst->SetArrayField(TEXT("player_properties"), PArr);
		}
		if (!ResolvedTransProps.IsEmpty())
		{
			TArray<TSharedPtr<FJsonValue>> TArr;
			for (const FString& T : ResolvedTransProps)
			{
				TArr.Add(MakeShared<FJsonValueString>(T));
			}
			ProvInst->SetArrayField(TEXT("transition_result_properties"), TArr);
		}

		TArray<TSharedPtr<FJsonValue>> VarsList;
		const TArray<TSharedPtr<FJsonValue>>* ReqVars = nullptr;
		if (SpecObj->TryGetArrayField(TEXT("variables"), ReqVars) && ReqVars)
		{
			for (const TSharedPtr<FJsonValue>& VV : *ReqVars)
			{
				FString VName;
				if (VV.IsValid() && VV->TryGetString(VName) && !VName.IsEmpty())
				{
					VarsList.Add(MakeShared<FJsonValueString>(VName));
				}
			}
			ProvInst->SetArrayField(TEXT("variables"), VarsList);
		}

		bool bIncludeActivePlayers = ResolvedPlayerProps.IsEmpty();
		SpecObj->TryGetBoolField(TEXT("include_active_players"), bIncludeActivePlayers);
		double MaxActivePlayersNum = bIncludeActivePlayers ? 6.0 : 0.0;
		SpecObj->TryGetNumberField(TEXT("max_active_players"), MaxActivePlayersNum);
		const int32 MaxActivePlayers = FMath::Clamp(static_cast<int32>(MaxActivePlayersNum), 0, 16);
		ProvInst->SetBoolField(TEXT("include_active_players"), bIncludeActivePlayers);
		ProvInst->SetNumberField(TEXT("max_active_players"), MaxActivePlayers);

		const int32 EstInstChars = EstimateInstanceFrameTChars(
			MachinesList.IsEmpty() ? 4 : MachinesList.Num(),
			ResolvedPlayerProps.Num(),
			ResolvedTransProps.Num(),
			VarsList.Num(),
			bIncludeActivePlayers,
			MaxActivePlayers);

		if (EstimatedFrameChars + EstInstChars > MaxOutputChars)
		{
			if (!Selector.bRequired)
			{
				TSharedPtr<FJsonObject> Om = MakeShared<FJsonObject>();
				Om->SetStringField(TEXT("alias"), Selector.Alias);
				Om->SetStringField(TEXT("reason"), TEXT("optional_target_omitted_to_stay_within_budget"));
				Om->SetNumberField(TEXT("estimated_tchars"), EstInstChars);
				OmissionsArr.Add(MakeShared<FJsonValueObject>(Om));
				continue;
			}
			bAdmitted = false;
			TSharedPtr<FJsonObject> Rej = MakeShared<FJsonObject>();
			Rej->SetStringField(TEXT("alias"), Selector.Alias);
			Rej->SetStringField(TEXT("reason"), TEXT("required_target_exceeds_frame_tchar_budget"));
			Rej->SetNumberField(TEXT("estimated_tchars"), EstInstChars);
			Rej->SetNumberField(TEXT("remaining_budget_tchars"), MaxOutputChars - EstimatedFrameChars);
			RejectionsArr.Add(MakeShared<FJsonValueObject>(Rej));
		}

		EstimatedFrameChars += EstInstChars;
		ProviderInstancesArr.Add(MakeShared<FJsonValueObject>(ProvInst));
	}

	const FString CombinedManifestId = HashUtf8Blake3(FString::Printf(
		TEXT("%s|%s|%llu|%s"),
		*Inventory.ComponentPath,
		*Inventory.AttachmentSignature,
		static_cast<unsigned long long>(Inventory.AttachmentEpoch),
		*EncodeCompactJson(StructureManifestsByClass)));

	TSharedPtr<FJsonObject> ProviderOpts = MakeShared<FJsonObject>();
	ProviderOpts->SetStringField(TEXT("component_name"), Inventory.ComponentName);
	ProviderOpts->SetStringField(TEXT("manifest_id"), CombinedManifestId);
	ProviderOpts->SetStringField(TEXT("expected_attachment_signature"), Inventory.AttachmentSignature);
	ProviderOpts->SetNumberField(TEXT("expected_attachment_epoch"), static_cast<double>(Inventory.AttachmentEpoch));
	ProviderOpts->SetStringField(TEXT("on_stale"), OnStale);
	ProviderOpts->SetNumberField(TEXT("max_output_chars"), MaxOutputChars);
	ProviderOpts->SetArrayField(TEXT("instances"), ProviderInstancesArr);

	const TArray<TSharedPtr<FJsonValue>>* BonesArr = nullptr;
	if (Params->TryGetArrayField(TEXT("bones"), BonesArr) && BonesArr)
	{
		ProviderOpts->SetArrayField(TEXT("bones"), *BonesArr);
		EstimatedFrameChars += BonesArr->Num() * 240;
	}
	const TArray<TSharedPtr<FJsonValue>>* SocketsArr = nullptr;
	if (Params->TryGetArrayField(TEXT("sockets"), SocketsArr) && SocketsArr)
	{
		ProviderOpts->SetArrayField(TEXT("sockets"), *SocketsArr);
		EstimatedFrameChars += SocketsArr->Num() * 240;
	}

	// Self-validate generated provider_options against our exact provider validator and MonolithPIE 16384 limit.
	FMonolithPIEAdaptiveAnimationProvider Validator;
	FString ValidationError;
	const bool bProviderValid = !ProviderInstancesArr.IsEmpty() && Validator.ValidateOptions(ProviderOpts, ValidationError);
	const int32 ProviderOptionsChars = EncodeCompactJson(ProviderOpts).Len();
	if (!bProviderValid)
	{
		bAdmitted = false;
		TSharedPtr<FJsonObject> Rej = MakeShared<FJsonObject>();
		Rej->SetStringField(TEXT("reason"), TEXT("provider_options_validation_failed"));
		Rej->SetStringField(TEXT("detail"), ValidationError);
		RejectionsArr.Add(MakeShared<FJsonValueObject>(Rej));
	}
	if (ProviderOptionsChars > SharedPieMaxProviderOptionsChars)
	{
		bAdmitted = false;
		TSharedPtr<FJsonObject> Rej = MakeShared<FJsonObject>();
		Rej->SetStringField(TEXT("reason"), TEXT("provider_options_exceeds_shared_pie_16384_limit"));
		Rej->SetNumberField(TEXT("measured_tchars"), ProviderOptionsChars);
		Rej->SetNumberField(TEXT("limit_tchars"), SharedPieMaxProviderOptionsChars);
		RejectionsArr.Add(MakeShared<FJsonValueObject>(Rej));
	}
	if (EstimatedFrameChars > MaxOutputChars)
	{
		bAdmitted = false;
	}

	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("schema"), SamplingPlanSchema);
	Root->SetBoolField(TEXT("admitted"), bAdmitted);
	Root->SetStringField(TEXT("manifest_id"), CombinedManifestId);
	Root->SetStringField(TEXT("world_path"), Lookup.World->GetPathName());
	Root->SetStringField(TEXT("actor_path"), Lookup.Actor->GetPathName());
	Root->SetStringField(TEXT("component_name"), Inventory.ComponentName);
	Root->SetStringField(TEXT("attachment_signature"), Inventory.AttachmentSignature);
	Root->SetNumberField(TEXT("attachment_epoch"), static_cast<double>(Inventory.AttachmentEpoch));
	Root->SetNumberField(TEXT("instance_inventory_count"), Inventory.Instances.Num());

	TSharedPtr<FJsonObject> BudgetObj = MakeShared<FJsonObject>();
	BudgetObj->SetNumberField(TEXT("provider_options_tchars"), ProviderOptionsChars);
	BudgetObj->SetNumberField(TEXT("provider_options_limit_tchars"), SharedPieMaxProviderOptionsChars);
	BudgetObj->SetNumberField(TEXT("estimated_frame_provider_tchars"), EstimatedFrameChars);
	BudgetObj->SetNumberField(TEXT("provider_output_budget_tchars"), MaxOutputChars);
	BudgetObj->SetNumberField(TEXT("shared_pie_max_row_tchars"), SharedPieMaxRowChars);
	Root->SetObjectField(TEXT("budget_report"), BudgetObj);

	// Separated static structure manifest (save once) vs compact per-frame provider_options (pass to pie.open_session).
	Root->SetObjectField(TEXT("structure_manifests_by_class"), StructureManifestsByClass);

	TSharedPtr<FJsonObject> OpenSessionFragment = MakeShared<FJsonObject>();
	OpenSessionFragment->SetArrayField(TEXT("providers"), MakeStringArray({ ProviderName }));
	TSharedPtr<FJsonObject> WrappedOpts = MakeShared<FJsonObject>();
	WrappedOpts->SetObjectField(ProviderName, ProviderOpts);
	OpenSessionFragment->SetObjectField(TEXT("provider_options"), WrappedOpts);
	Root->SetObjectField(TEXT("pie_open_session_fragment"), OpenSessionFragment);

	Root->SetArrayField(TEXT("wait_until_helpers"), WaitUntilHelpersArr);
	Root->SetStringField(TEXT("binding_healthy_pointer"), TEXT("/endpoints/0/providers/0/data/binding_healthy"));
	Root->SetStringField(TEXT("protocol_boundary_note"),
		TEXT("On staleness, adaptive_animation withholds compiled node reads, sets binding_healthy=false + boundary_events, and MonolithPIE records a stale boundary event in events.jsonl so client poll/offline analysis can cancel cleanly and reject stale frames."));
	Root->SetArrayField(TEXT("rejections"), RejectionsArr);
	Root->SetArrayField(TEXT("omissions"), OmissionsArr);

	return FMonolithActionResult::Success(Root);
}
