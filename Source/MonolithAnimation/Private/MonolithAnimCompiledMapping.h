#pragma once

#include "CoreMinimal.h"
#include "MonolithAnimAdaptiveTypes.h"

class UAnimBlueprint;
class UAnimBlueprintGeneratedClass;
class UAnimInstance;
class USkeletalMeshComponent;

namespace MonolithAnimAdaptive
{
	struct FCompiledMappingQueryOptions
	{
		bool bIncludeHierarchy = true;
		bool bIncludeFoldedPins = false;
		FString FilterNodeGuid;
		FString FilterGraphPath;
		FString FilterNodeClass;
	};

	struct FCompiledMappingResult
	{
		bool bSuccess = false;
		FString Error;
		FString ManifestId;
		FString AssetPath;
		FString GeneratedClassPath;
		FString SourceTopologyFingerprint;
		FString AuthoredParamsFingerprint;
		FString CompiledLayoutFingerprint;
		uint64 CompileGeneration = 0;
		bool bCompileInProgress = false;
		FString DebugMappingStatus; // "available" | "partial" | "unavailable"
		TSharedPtr<FJsonObject> Json;
	};

	/**
	 * Resolve a UAnimBlueprint and/or UAnimBlueprintGeneratedClass from either an asset path
	 * (/Game/.../ABP or /Game/.../ABP.ABP) or a generated class path (/Game/.../ABP.ABP_C).
	 * Strictly read-only: never compiles or mutates assets.
	 */
	bool ResolveAnimBlueprintAndClass(
		const FString& AssetOrClassPath,
		UAnimBlueprint*& OutAnimBlueprint,
		UAnimBlueprintGeneratedClass*& OutAnimClass,
		FString& OutError);

	/**
	 * Build a complete source-GUID <-> compiled property/index/state/transition mapping
	 * using UE5.8 FAnimBlueprintDebugData (WITH_EDITORONLY_DATA).
	 * Explicitly reports unique/multiple/missing/ambiguous/unavailable; never guesses suffixes.
	 */
	FCompiledMappingResult ExtractCompiledMapping(
		UAnimBlueprint* AnimBlueprint,
		UAnimBlueprintGeneratedClass* AnimClass,
		const FCompiledMappingQueryOptions& Options);

	struct FDiscoveredMeshAnimInstance
	{
		FAttachedAnimInstanceDescriptor Descriptor;
		UAnimInstance* AnimInstance = nullptr;
	};

	struct FDiscoveredMeshInventory
	{
		USkeletalMeshComponent* MeshComponent = nullptr;
		FString ComponentPath;
		FString ComponentName;
		bool bRegistered = false;
		bool bMeshParallelEvaluationActive = false;
		TArray<FDiscoveredMeshAnimInstance> Instances;
		FString AttachmentSignature;
		uint64 AttachmentEpoch = 1;
		bool bAttachmentChangedSinceLastObserve = false;
		bool bAttachmentCacheHit = false;
	};

	/**
	 * Discover all currently attached main, linked, and post-process AnimInstances on a SkeletalMeshComponent,
	 * using change-driven class/attachment caches on steady frames and resolving parent LinkedAnimLayer/LinkedAnimGraph
	 * provenance only when attachment or compile generation changes (never forcing evaluation).
	 */
	FDiscoveredMeshInventory DiscoverMeshAnimInstances(USkeletalMeshComponent* Mesh);

	/** Serialize one discovered mesh inventory (plus optional lightweight state-machine summary). */
	TSharedPtr<FJsonObject> SerializeMeshInventory(
		const FDiscoveredMeshInventory& Inventory,
		bool bIncludeStateMachinesSummary);
}
