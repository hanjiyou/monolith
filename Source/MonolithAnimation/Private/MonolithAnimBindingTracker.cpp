#include "MonolithAnimBindingTracker.h"

#include "Animation/AnimBlueprint.h"
#include "Animation/AnimBlueprintGeneratedClass.h"
#include "Animation/AnimClassInterface.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimStateMachineTypes.h"
#include "BlueprintCompilationManager.h"
#include "Components/SkeletalMeshComponent.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace
{
	uint64 MakeMeshKey(const UWorld* World, const USkeletalMeshComponent* Mesh)
	{
		const uint64 WorldId = World ? static_cast<uint64>(World->GetUniqueID()) : 0ULL;
		const uint64 MeshId = Mesh ? static_cast<uint64>(Mesh->GetUniqueID()) : 0ULL;
		return (WorldId << 32) | MeshId;
	}

	uint32 FloatToBits(float Value)
	{
		uint32 Bits = 0;
		static_assert(sizeof(Bits) == sizeof(Value), "float must be 32 bits");
		FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
		return Bits;
	}
}

FMonolithAnimBindingTracker& FMonolithAnimBindingTracker::Get()
{
	static FMonolithAnimBindingTracker Instance;
	return Instance;
}

void FMonolithAnimBindingTracker::Startup()
{
	if (bStarted)
	{
		return;
	}
	bStarted = true;

	if (GEditor)
	{
		PreCompileHandle = GEditor->OnBlueprintPreCompile().AddRaw(this, &FMonolithAnimBindingTracker::HandleBlueprintPreCompile);
		CompiledHandle = GEditor->OnBlueprintCompiled().AddRaw(this, &FMonolithAnimBindingTracker::HandleBlueprintCompiled);
		ReinstancedHandle = GEditor->OnBlueprintReinstanced().AddRaw(this, &FMonolithAnimBindingTracker::HandleBlueprintReinstanced);
	}
	ObjectsReinstancedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddRaw(this, &FMonolithAnimBindingTracker::HandleObjectsReinstanced);
	PrePIEEndedHandle = FEditorDelegates::PrePIEEnded.AddRaw(this, &FMonolithAnimBindingTracker::HandlePrePIEEnded);
}

void FMonolithAnimBindingTracker::Shutdown()
{
	if (!bStarted)
	{
		return;
	}
	if (GEditor)
	{
		if (PreCompileHandle.IsValid())
		{
			GEditor->OnBlueprintPreCompile().Remove(PreCompileHandle);
		}
		if (CompiledHandle.IsValid())
		{
			GEditor->OnBlueprintCompiled().Remove(CompiledHandle);
		}
		if (ReinstancedHandle.IsValid())
		{
			GEditor->OnBlueprintReinstanced().Remove(ReinstancedHandle);
		}
	}
	if (ObjectsReinstancedHandle.IsValid())
	{
		FCoreUObjectDelegates::OnObjectsReinstanced.Remove(ObjectsReinstancedHandle);
	}
	if (PrePIEEndedHandle.IsValid())
	{
		FEditorDelegates::PrePIEEnded.Remove(PrePIEEndedHandle);
	}

	PreCompileHandle.Reset();
	CompiledHandle.Reset();
	ReinstancedHandle.Reset();
	ObjectsReinstancedHandle.Reset();
	PrePIEEndedHandle.Reset();
	ClassStates.Empty();
	MeshStates.Empty();
	bStarted = false;
}

bool FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(
	bool bGlobalReinstancing,
	bool bGlobalCompilingBlueprint,
	bool bGeneratedClassLayoutReady,
	bool bBlueprintBeingCompiled,
	bool bBlueprintQueuedForCompilation,
	bool bBlueprintRegeneratingOnLoad)
{
	return bGlobalReinstancing
		|| bGlobalCompilingBlueprint
		|| !bGeneratedClassLayoutReady
		|| bBlueprintBeingCompiled
		|| bBlueprintQueuedForCompilation
		|| bBlueprintRegeneratingOnLoad;
}

bool FMonolithAnimBindingTracker::IsGlobalCompileInProgress()
{
	return EvaluateLiveCompileInProgress(
		GIsReinstancing.load(),
		GCompilingBlueprint,
		FBlueprintCompilationManager::IsGeneratedClassLayoutReady());
}

bool FMonolithAnimBindingTracker::IsClassCompileInProgress(const UClass* AnimClass)
{
	const UBlueprint* SourceBP = AnimClass ? Cast<UBlueprint>(AnimClass->ClassGeneratedBy) : nullptr;
	return EvaluateLiveCompileInProgress(
		GIsReinstancing.load(),
		GCompilingBlueprint,
		FBlueprintCompilationManager::IsGeneratedClassLayoutReady(),
		SourceBP ? static_cast<bool>(SourceBP->bBeingCompiled) : false,
		SourceBP ? static_cast<bool>(SourceBP->bQueuedForCompilation) : false,
		SourceBP ? static_cast<bool>(SourceBP->bIsRegeneratingOnLoad) : false);
}

FString FMonolithAnimBindingTracker::ComputeCompiledLayoutFingerprint(const UClass* AnimClass)
{
	if (!AnimClass)
	{
		return FString();
	}

	const IAnimClassInterface* Interface = IAnimClassInterface::GetFromClass(AnimClass);
	if (!Interface)
	{
		return MonolithAnimAdaptive::HashUtf8Blake3(FString::Printf(TEXT("no_anim_class_interface|%s"), *AnimClass->GetPathName()));
	}

	FString Canonical;
	Canonical.Reserve(4096);
	Canonical += TEXT("class=");
	Canonical += AnimClass->GetPathName();
	Canonical += TEXT("\n");

	const TArray<FStructProperty*>& Properties = Interface->GetAnimNodeProperties();
	const int32 PropertyCount = FMath::Min(Properties.Num(), MonolithAnimAdaptive::MaxScannedAnimNodeProperties);
	Canonical += FString::Printf(TEXT("node_props=%d/%d\n"), PropertyCount, Properties.Num());
	for (int32 ArrayPos = 0; ArrayPos < PropertyCount; ++ArrayPos)
	{
		const FStructProperty* Prop = Properties[ArrayPos];
		const int32 AllocatedIndex = MonolithAnimAdaptive::PropertyArrayPosToAllocatedIndex(ArrayPos, Properties.Num());
		if (!Prop || !Prop->Struct)
		{
			Canonical += FString::Printf(TEXT("p[%d/%d]=null\n"), ArrayPos, AllocatedIndex);
			continue;
		}
		Canonical += FString::Printf(
			TEXT("p[%d/%d]=%s:%s\n"),
			ArrayPos,
			AllocatedIndex,
			*Prop->GetName(),
			*Prop->Struct->GetPathName());
	}

	const TArray<FBakedAnimationStateMachine>& BakedMachines = Interface->GetBakedStateMachines();
	Canonical += FString::Printf(TEXT("baked_machines=%d\n"), BakedMachines.Num());
	for (int32 MIdx = 0; MIdx < BakedMachines.Num(); ++MIdx)
	{
		const FBakedAnimationStateMachine& Machine = BakedMachines[MIdx];
		Canonical += FString::Printf(
			TEXT("m[%d]=%s|init=%d|states=%d|trans=%d\n"),
			MIdx,
			*Machine.MachineName.ToString(),
			Machine.InitialState,
			Machine.States.Num(),
			Machine.Transitions.Num());

		for (int32 SIdx = 0; SIdx < Machine.States.Num(); ++SIdx)
		{
			const FBakedAnimationState& State = Machine.States[SIdx];
			Canonical += FString::Printf(
				TEXT(" s[%d]=%s|root=%d|entry=%d|conduit=%d|reset=%d|players="),
				SIdx,
				*State.StateName.ToString(),
				State.StateRootNodeIndex,
				State.EntryRuleNodeIndex,
				State.bIsAConduit ? 1 : 0,
				State.bAlwaysResetOnEntry ? 1 : 0);
			for (int32 PlayerIdx : State.PlayerNodeIndices)
			{
				Canonical += FString::Printf(TEXT("%d,"), PlayerIdx);
			}
			Canonical += TEXT("|layers=");
			for (int32 LayerIdx : State.LayerNodeIndices)
			{
				Canonical += FString::Printf(TEXT("%d,"), LayerIdx);
			}
			Canonical += TEXT("|exits=");
			for (const FBakedStateExitTransition& Exit : State.Transitions)
			{
				Canonical += FString::Printf(
					TEXT("(%d:%d:%d:%d:%d:%u)"),
					Exit.TransitionIndex,
					Exit.CanTakeDelegateIndex,
					Exit.CustomResultNodeIndex,
					Exit.bDesiredTransitionReturnValue ? 1 : 0,
					Exit.bAutomaticRemainingTimeRule ? 1 : 0,
					FloatToBits(Exit.AutomaticRuleTriggerTime));
			}
			Canonical += TEXT("\n");
		}

		for (int32 TIdx = 0; TIdx < Machine.Transitions.Num(); ++TIdx)
		{
			const FAnimationTransitionBetweenStates& Trans = Machine.Transitions[TIdx];
			Canonical += FString::Printf(
				TEXT(" t[%d]=%d->%d|dur=%u|minre=%u|blend=%d|logic=%d|sn=%d|en=%d|in=%d\n"),
				TIdx,
				Trans.PreviousState,
				Trans.NextState,
				FloatToBits(Trans.CrossfadeDuration),
				FloatToBits(Trans.MinTimeBeforeReentry),
				static_cast<int32>(Trans.BlendMode),
				static_cast<int32>(Trans.LogicType.GetValue()),
				Trans.StartNotify,
				Trans.EndNotify,
				Trans.InterruptNotify);
		}
	}

	return MonolithAnimAdaptive::HashUtf8Blake3(Canonical);
}

FMonolithAnimBindingTracker::FClassGenerationSnapshot FMonolithAnimBindingTracker::ObserveClassGeneration(
	const UClass* AnimClass,
	bool bForceRecompute)
{
	FClassGenerationSnapshot Snapshot;
	if (!AnimClass)
	{
		return Snapshot;
	}

	const FString ClassPath = AnimClass->GetPathName();
	FTrackedClassState& State = ClassStates.FindOrAdd(ClassPath);

	// Check live UE5.8 compile/reinstance truth BEFORE reading AnimNodeProperties/BakedStateMachines!
	if (IsClassCompileInProgress(AnimClass))
	{
		Snapshot.CompileGeneration = State.CompileGeneration;
		Snapshot.CompiledLayoutFingerprint = State.CachedLayoutFingerprint;
		Snapshot.bCompileInProgress = true;
		Snapshot.bCacheHit = false;
		Snapshot.LastReinstancedFrame = State.LastReinstancedFrame;
		return Snapshot;
	}

	const uint32 ClassUniqueId = AnimClass->GetUniqueID();
	const bool bCacheHit = !bForceRecompute
		&& !State.bLayoutDirty
		&& State.CachedClassPtr.Get() == AnimClass
		&& State.CachedClassUniqueId == ClassUniqueId
		&& !State.CachedLayoutFingerprint.IsEmpty();

	if (bCacheHit)
	{
		Snapshot.CompileGeneration = State.CompileGeneration;
		Snapshot.CompiledLayoutFingerprint = State.CachedLayoutFingerprint;
		Snapshot.bCompileInProgress = false;
		Snapshot.bCacheHit = true;
		Snapshot.LastReinstancedFrame = State.LastReinstancedFrame;
		return Snapshot;
	}

	// Recompute layout fingerprint ONLY on first observation, UClass change, or after compile/reinstance invalidation.
	const FString LayoutFingerprint = ComputeCompiledLayoutFingerprint(AnimClass);
	++LayoutRecomputeCount;
	if (!State.CachedLayoutFingerprint.IsEmpty() && State.CachedLayoutFingerprint != LayoutFingerprint)
	{
		++State.CompileGeneration;
	}
	State.CachedClassPtr = AnimClass;
	State.CachedClassUniqueId = ClassUniqueId;
	State.CachedLayoutFingerprint = LayoutFingerprint;
	State.bLayoutDirty = false;

	Snapshot.CompileGeneration = State.CompileGeneration;
	Snapshot.CompiledLayoutFingerprint = LayoutFingerprint;
	Snapshot.bCompileInProgress = false;
	Snapshot.bCacheHit = false;
	Snapshot.LastReinstancedFrame = State.LastReinstancedFrame;
	return Snapshot;
}

bool FMonolithAnimBindingTracker::TryReuseMeshAttachmentCache(
	const UWorld* World,
	const USkeletalMeshComponent* Mesh,
	const TArray<MonolithAnimAdaptive::FAttachmentFastKey>& FastKeys,
	FMeshAttachmentCacheResult& OutResult) const
{
	if (!World || !Mesh)
	{
		return false;
	}
	const FTrackedMeshState* State = MeshStates.Find(MakeMeshKey(World, Mesh));
	if (!State || State->LastSignature.IsEmpty() || State->LastFastKeys != FastKeys)
	{
		return false;
	}

	OutResult.bCacheHit = true;
	OutResult.AttachmentEpoch = State->AttachmentEpoch;
	OutResult.AttachmentSignature = State->LastSignature;
	OutResult.CachedDescriptors = State->CachedDescriptors;
	return true;
}

FMonolithAnimBindingTracker::FMeshEpochSnapshot FMonolithAnimBindingTracker::CommitMeshAttachment(
	const UWorld* World,
	const USkeletalMeshComponent* Mesh,
	const TArray<MonolithAnimAdaptive::FAttachmentFastKey>& FastKeys,
	const TArray<MonolithAnimAdaptive::FAttachedAnimInstanceDescriptor>& Descriptors,
	const FString& AttachmentSignature)
{
	FMeshEpochSnapshot Snapshot;
	Snapshot.CurrentSignature = AttachmentSignature;
	if (!World || !Mesh)
	{
		return Snapshot;
	}

	FTrackedMeshState& State = MeshStates.FindOrAdd(MakeMeshKey(World, Mesh));
	if (State.LastSignature.IsEmpty())
	{
		State.LastSignature = AttachmentSignature;
		Snapshot.AttachmentEpoch = State.AttachmentEpoch;
		Snapshot.bChangedSinceLastObserve = false;
		Snapshot.PreviousSignature = AttachmentSignature;
	}
	else if (State.LastSignature != AttachmentSignature)
	{
		Snapshot.PreviousSignature = State.LastSignature;
		++State.AttachmentEpoch;
		State.LastSignature = AttachmentSignature;
		Snapshot.AttachmentEpoch = State.AttachmentEpoch;
		Snapshot.bChangedSinceLastObserve = true;
	}
	else
	{
		Snapshot.PreviousSignature = State.LastSignature;
		Snapshot.AttachmentEpoch = State.AttachmentEpoch;
		Snapshot.bChangedSinceLastObserve = false;
	}

	State.LastFastKeys = FastKeys;
	State.CachedDescriptors = Descriptors;
	return Snapshot;
}

void FMonolithAnimBindingTracker::MarkAllClassLayoutsDirty()
{
	for (TPair<FString, FTrackedClassState>& Pair : ClassStates)
	{
		Pair.Value.bLayoutDirty = true;
	}
}

void FMonolithAnimBindingTracker::HandleBlueprintPreCompile(UBlueprint* Blueprint)
{
	if (!IsValid(Blueprint) || !Cast<UAnimBlueprint>(Blueprint))
	{
		return;
	}

	++GlobalPreCompileEventCounter;
	if (const UClass* GenClass = Blueprint->GeneratedClass)
	{
		FTrackedClassState& State = ClassStates.FindOrAdd(GenClass->GetPathName());
		++State.CompileGeneration;
		State.bLayoutDirty = true;
	}
}

void FMonolithAnimBindingTracker::HandleBlueprintCompiled()
{
	++GlobalCompileEventCounter;
	MarkAllClassLayoutsDirty();
}

void FMonolithAnimBindingTracker::HandleBlueprintReinstanced()
{
	++GlobalReinstanceEventCounter;
	MarkAllClassLayoutsDirty();
	for (TPair<uint64, FTrackedMeshState>& Pair : MeshStates)
	{
		Pair.Value.LastFastKeys.Reset();
	}
}

void FMonolithAnimBindingTracker::HandleObjectsReinstanced(const TMap<UObject*, UObject*>& ReplacementMap)
{
	TSet<FString> TouchedClasses;
	for (const TPair<UObject*, UObject*>& Pair : ReplacementMap)
	{
		const UObject* NewObj = Pair.Value;
		if (!IsValid(NewObj))
		{
			continue;
		}
		if (const UAnimInstance* NewAnim = Cast<UAnimInstance>(NewObj))
		{
			if (const UClass* AnimClass = NewAnim->GetClass())
			{
				TouchedClasses.Add(AnimClass->GetPathName());
			}
		}
		else if (const UAnimBlueprintGeneratedClass* NewAnimClass = Cast<UAnimBlueprintGeneratedClass>(NewObj))
		{
			TouchedClasses.Add(NewAnimClass->GetPathName());
		}
	}

	for (const FString& ClassPath : TouchedClasses)
	{
		FTrackedClassState& State = ClassStates.FindOrAdd(ClassPath);
		++State.CompileGeneration;
		State.bLayoutDirty = true;
		State.LastReinstancedFrame = GFrameCounter;
	}
}

void FMonolithAnimBindingTracker::HandlePrePIEEnded(bool /*bIsSimulating*/)
{
	MeshStates.Empty();
}
