#pragma once

#include "CoreMinimal.h"
#include "MonolithAnimAdaptiveTypes.h"

class UBlueprint;
class UClass;
class UObject;
class USkeletalMeshComponent;
class UWorld;

/**
 * Game-thread-only observer tracking Blueprint compile/reinstance generations and
 * per-mesh attachment epochs with change-driven caching (zero per-frame rehashing on steady frames).
 */
class FMonolithAnimBindingTracker
{
public:
	static FMonolithAnimBindingTracker& Get();

	void Startup();
	void Shutdown();

	/** Deterministic BLAKE3 fingerprint of an AnimClass's compiled node properties and baked state machines. */
	static FString ComputeCompiledLayoutFingerprint(const UClass* AnimClass);

	/** Pure predicate for unit-testing live UE5.8 compile/reinstance truth flags without latching. */
	static bool EvaluateLiveCompileInProgress(
		bool bGlobalReinstancing,
		bool bGlobalCompilingBlueprint,
		bool bGeneratedClassLayoutReady,
		bool bBlueprintBeingCompiled = false,
		bool bBlueprintQueuedForCompilation = false,
		bool bBlueprintRegeneratingOnLoad = false);

	/** Live UE5.8 global compile/reinstance state (never latches across suppressed broadcasts). */
	static bool IsGlobalCompileInProgress();

	/** Live UE5.8 compile/reinstance state for a specific generated AnimClass (includes global state). */
	static bool IsClassCompileInProgress(const UClass* AnimClass);

	struct FClassGenerationSnapshot
	{
		uint64 CompileGeneration = 1;
		FString CompiledLayoutFingerprint;
		bool bCompileInProgress = false;
		bool bCacheHit = false;
		uint64 LastReinstancedFrame = 0;
	};

	/**
	 * Return observer-owned generation info for an AnimClass.
	 * Uses O(1) cached layout fingerprint on steady frames; recomputes only on first sight,
	 * UClass/UniqueId change, or after a Blueprint compile/reinstance event.
	 */
	FClassGenerationSnapshot ObserveClassGeneration(const UClass* AnimClass, bool bForceRecompute = false);

	struct FMeshAttachmentCacheResult
	{
		bool bCacheHit = false;
		uint64 AttachmentEpoch = 1;
		FString AttachmentSignature;
		TArray<MonolithAnimAdaptive::FAttachedAnimInstanceDescriptor> CachedDescriptors;
	};

	/** Fast O(1) check: if the mesh's (Role, InstanceUniqueId, ClassUniqueId, CompileGeneration) list is unchanged, reuse cached descriptors & signature. */
	bool TryReuseMeshAttachmentCache(
		const UWorld* World,
		const USkeletalMeshComponent* Mesh,
		const TArray<MonolithAnimAdaptive::FAttachmentFastKey>& FastKeys,
		FMeshAttachmentCacheResult& OutResult) const;

	struct FMeshEpochSnapshot
	{
		uint64 AttachmentEpoch = 1;
		bool bChangedSinceLastObserve = false;
		FString PreviousSignature;
		FString CurrentSignature;
	};

	/** Commit freshly computed attachment descriptors & signature to the mesh cache and advance epoch if signature changed. */
	FMeshEpochSnapshot CommitMeshAttachment(
		const UWorld* World,
		const USkeletalMeshComponent* Mesh,
		const TArray<MonolithAnimAdaptive::FAttachmentFastKey>& FastKeys,
		const TArray<MonolithAnimAdaptive::FAttachedAnimInstanceDescriptor>& Descriptors,
		const FString& AttachmentSignature);

	/** Mark all cached class layouts dirty so next observation recomputes once (used on compile events & tests). */
	void MarkAllClassLayoutsDirty();

	bool IsAnyCompileInProgress() const { return IsGlobalCompileInProgress(); }
	int32 GetTrackedClassCount() const { return ClassStates.Num(); }
	int32 GetTrackedMeshCount() const { return MeshStates.Num(); }
	uint64 GetLayoutRecomputeCount() const { return LayoutRecomputeCount; }
	uint64 GetGlobalPreCompileEventCounter() const { return GlobalPreCompileEventCounter; }
	uint64 GetGlobalCompileEventCounter() const { return GlobalCompileEventCounter; }
	uint64 GetGlobalReinstanceEventCounter() const { return GlobalReinstanceEventCounter; }

private:
	FMonolithAnimBindingTracker() = default;

	void HandleBlueprintPreCompile(UBlueprint* Blueprint);
	void HandleBlueprintCompiled();
	void HandleBlueprintReinstanced();
	void HandleObjectsReinstanced(const TMap<UObject*, UObject*>& ReplacementMap);
	void HandlePrePIEEnded(bool bIsSimulating);

	struct FTrackedClassState
	{
		uint64 CompileGeneration = 1;
		uint32 CachedClassUniqueId = 0;
		TWeakObjectPtr<const UClass> CachedClassPtr;
		FString CachedLayoutFingerprint;
		bool bLayoutDirty = true;
		uint64 LastReinstancedFrame = 0;
	};

	struct FTrackedMeshState
	{
		uint64 AttachmentEpoch = 1;
		FString LastSignature;
		TArray<MonolithAnimAdaptive::FAttachmentFastKey> LastFastKeys;
		TArray<MonolithAnimAdaptive::FAttachedAnimInstanceDescriptor> CachedDescriptors;
	};

	bool bStarted = false;
	FDelegateHandle PreCompileHandle;
	FDelegateHandle CompiledHandle;
	FDelegateHandle ReinstancedHandle;
	FDelegateHandle ObjectsReinstancedHandle;
	FDelegateHandle PrePIEEndedHandle;

	TMap<FString, FTrackedClassState> ClassStates; // Key: ClassPath
	TMap<uint64, FTrackedMeshState> MeshStates;    // Key: (uint64(WorldUniqueId) << 32) | MeshUniqueId

	uint64 LayoutRecomputeCount = 0;
	uint64 GlobalPreCompileEventCounter = 0;
	uint64 GlobalCompileEventCounter = 0;
	uint64 GlobalReinstanceEventCounter = 0;
};
