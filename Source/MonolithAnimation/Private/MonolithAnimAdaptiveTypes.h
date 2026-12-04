#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Hash/Blake3.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace MonolithAnimAdaptive
{
	inline constexpr TCHAR NamespaceName[] = TEXT("animation");
	inline constexpr TCHAR ProviderName[] = TEXT("adaptive_animation");
	inline constexpr TCHAR CapabilitiesSchemaVersion[] = TEXT("monolith.animation.adaptive.v1");
	inline constexpr TCHAR ProviderSchemaVersion[] = TEXT("monolith.pie.adaptive_animation.v1");
	inline constexpr TCHAR StructureManifestSchema[] = TEXT("monolith.animation.structure_manifest.v1");
	inline constexpr TCHAR SamplingPlanSchema[] = TEXT("monolith.animation.sampling_plan.v1");

	// Shared MonolithPIE hard limits (MonolithPIEActions.cpp).
	inline constexpr int32 SharedPieMaxRowChars = 65536;
	inline constexpr int32 SharedPieMaxProviderOptionsChars = 16384;
	inline constexpr int32 DefaultProviderOutputBudgetChars = 48000;
	inline constexpr int32 MinProviderOutputBudgetChars = 1024;
	inline constexpr int32 MaxProviderOutputBudgetChars = 56000;

	inline constexpr int32 MaxSelectedInstances = 16;
	inline constexpr int32 MaxMachinesPerInstance = 16;
	inline constexpr int32 MaxPlayersPerInstance = 32;
	inline constexpr int32 MaxTransitionsPerInstance = 32;
	inline constexpr int32 MaxVariablesPerInstance = 32;
	inline constexpr int32 MaxBonesOrSockets = 16;
	inline constexpr int32 MaxScannedAnimNodeProperties = 4096;
	inline constexpr int32 MaxScannedStatesPerMachine = 256;
	inline constexpr int32 MaxRelevantStatesPerMachine = 32;

	inline FString EncodeCompactJson(const TSharedPtr<FJsonObject>& Json)
	{
		if (!Json.IsValid())
		{
			return FString();
		}
		FString Output;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Output);
		if (!FJsonSerializer::Serialize(Json.ToSharedRef(), Writer))
		{
			return FString();
		}
		return Output;
	}

	inline FString HashUtf8Blake3(const FString& CanonicalText)
	{
		FTCHARToUTF8 Utf8(*CanonicalText);
		const FBlake3Hash Hash = FBlake3::HashBuffer(Utf8.Get(), static_cast<uint64>(Utf8.Length()));
		return LexToString(Hash);
	}

	inline void SetFiniteNumberOrNull(const TSharedPtr<FJsonObject>& Object, const TCHAR* FieldName, double Value)
	{
		if (FMath::IsFinite(Value))
		{
			Object->SetNumberField(FieldName, Value);
		}
		else
		{
			Object->SetField(FieldName, MakeShared<FJsonValueNull>());
		}
	}

	inline TSharedPtr<FJsonObject> MakeVectorJson(const FVector& Value)
	{
		TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
		SetFiniteNumberOrNull(Obj, TEXT("x"), Value.X);
		SetFiniteNumberOrNull(Obj, TEXT("y"), Value.Y);
		SetFiniteNumberOrNull(Obj, TEXT("z"), Value.Z);
		return Obj;
	}

	/** Compact key compared per frame to avoid recomputing attachment signatures/provenance when nothing changed. */
	struct FAttachmentFastKey
	{
		uint8 RoleCode = 0; // 1=main, 2=linked, 3=postprocess
		uint32 InstanceUniqueId = 0;
		uint32 ClassUniqueId = 0;
		uint64 CompileGeneration = 0;

		bool operator==(const FAttachmentFastKey& Other) const
		{
			return RoleCode == Other.RoleCode
				&& InstanceUniqueId == Other.InstanceUniqueId
				&& ClassUniqueId == Other.ClassUniqueId
				&& CompileGeneration == Other.CompileGeneration;
		}
	};

	/** Lightweight identity of a currently attached UAnimInstance on a SkeletalMeshComponent. */
	struct FAttachedAnimInstanceDescriptor
	{
		FString Role; // "main" | "linked" | "postprocess"
		FString InstancePath;
		uint32 InstanceUniqueId = 0;
		FString ClassPath;
		FString SourceBlueprintPath;
		uint64 CompileGeneration = 0;
		FString CompiledLayoutFingerprint;
		int32 InstanceOrdinalWithinClass = 0;

		// Provenance from parent's LinkedAnimGraph / LinkedAnimLayer node when Role == "linked".
		FString ParentInstancePath;
		FString ParentNodeProperty;
		FString ParentNodeGuid;
		FString LinkKind; // "linked_anim_layer" | "linked_anim_graph" | ""
		FString LayerInterface;
		FString LayerName;
		FString DynamicLinkFunction;
		bool bParentProvenanceResolved = false;
		bool bParallelEvaluationActive = false;
		bool bCompileInProgress = false;
	};

	/** Selector for uniquely identifying one attached UAnimInstance without guessing by name suffix. */
	struct FInstanceSelectorSpec
	{
		FString Alias;
		FString Role;                 // optional: "main" | "linked" | "postprocess"
		FString ClassPath;            // optional: exact generated class path
		FString InstancePath;         // optional: exact live instance path
		FString ParentNodeProperty;   // optional: parent's FAnimNode_LinkedAnim* property name
		FString ParentNodeGuid;       // optional: parent's source UAnimGraphNode_LinkedAnim* GUID
		FString LayerInterface;       // optional: UAnimLayerInterface path
		FString LayerName;            // optional: FAnimNode_LinkedAnimLayer::Layer name
		int32 InstanceOrdinalWithinClass = INDEX_NONE; // optional: explicit 0-based ordinal among same-class instances
		bool bRequired = true;

		bool HasAnyFilter() const
		{
			return !Role.IsEmpty() || !ClassPath.IsEmpty() || !InstancePath.IsEmpty()
				|| !ParentNodeProperty.IsEmpty() || !ParentNodeGuid.IsEmpty()
				|| !LayerInterface.IsEmpty() || !LayerName.IsEmpty()
				|| InstanceOrdinalWithinClass != INDEX_NONE;
		}
	};

	enum class ESelectorMatchStatus : uint8
	{
		Unique,
		Missing,
		Ambiguous,
		InvalidSelector
	};

	inline const TCHAR* LexToString(ESelectorMatchStatus Status)
	{
		switch (Status)
		{
		case ESelectorMatchStatus::Unique:          return TEXT("unique");
		case ESelectorMatchStatus::Missing:         return TEXT("missing");
		case ESelectorMatchStatus::Ambiguous:       return TEXT("ambiguous");
		case ESelectorMatchStatus::InvalidSelector: return TEXT("invalid_selector");
		default:                                    return TEXT("unknown");
		}
	}

	struct FSelectorMatchResult
	{
		ESelectorMatchStatus Status = ESelectorMatchStatus::Missing;
		int32 MatchedIndex = INDEX_NONE;
		TArray<int32> CandidateIndices;
	};

	inline FSelectorMatchResult MatchInstanceSelector(
		const TArray<FAttachedAnimInstanceDescriptor>& Inventory,
		const FInstanceSelectorSpec& Selector)
	{
		FSelectorMatchResult Result;
		if (!Selector.HasAnyFilter())
		{
			Result.Status = ESelectorMatchStatus::InvalidSelector;
			return Result;
		}

		for (int32 Index = 0; Index < Inventory.Num(); ++Index)
		{
			const FAttachedAnimInstanceDescriptor& Item = Inventory[Index];
			if (!Selector.Role.IsEmpty() && Item.Role != Selector.Role)
			{
				continue;
			}
			if (!Selector.ClassPath.IsEmpty() && Item.ClassPath != Selector.ClassPath)
			{
				continue;
			}
			if (!Selector.InstancePath.IsEmpty() && Item.InstancePath != Selector.InstancePath)
			{
				continue;
			}
			if (!Selector.ParentNodeProperty.IsEmpty() && Item.ParentNodeProperty != Selector.ParentNodeProperty)
			{
				continue;
			}
			if (!Selector.ParentNodeGuid.IsEmpty() && !Item.ParentNodeGuid.Equals(Selector.ParentNodeGuid, ESearchCase::IgnoreCase))
			{
				continue;
			}
			if (!Selector.LayerInterface.IsEmpty() && Item.LayerInterface != Selector.LayerInterface)
			{
				continue;
			}
			if (!Selector.LayerName.IsEmpty() && Item.LayerName != Selector.LayerName)
			{
				continue;
			}
			if (Selector.InstanceOrdinalWithinClass != INDEX_NONE && Item.InstanceOrdinalWithinClass != Selector.InstanceOrdinalWithinClass)
			{
				continue;
			}
			Result.CandidateIndices.Add(Index);
		}

		if (Result.CandidateIndices.IsEmpty())
		{
			Result.Status = ESelectorMatchStatus::Missing;
		}
		else if (Result.CandidateIndices.Num() == 1)
		{
			Result.Status = ESelectorMatchStatus::Unique;
			Result.MatchedIndex = Result.CandidateIndices[0];
		}
		else
		{
			Result.Status = ESelectorMatchStatus::Ambiguous;
		}
		return Result;
	}

	inline FString ComputeAttachmentSignatureFromDescriptors(
		const FString& ComponentPath,
		const TArray<FAttachedAnimInstanceDescriptor>& Inventory)
	{
		FString Canonical;
		Canonical.Reserve(Inventory.Num() * 192 + ComponentPath.Len() + 32);
		Canonical += TEXT("mesh=");
		Canonical += ComponentPath;
		Canonical += TEXT("\n");
		for (const FAttachedAnimInstanceDescriptor& Item : Inventory)
		{
			Canonical += FString::Printf(
				TEXT("role=%s|uid=%u|inst=%s|cls=%s|gen=%llu|layout=%s|parent=%s|pnode=%s|iface=%s|layer=%s|ord=%d\n"),
				*Item.Role,
				Item.InstanceUniqueId,
				*Item.InstancePath,
				*Item.ClassPath,
				static_cast<unsigned long long>(Item.CompileGeneration),
				*Item.CompiledLayoutFingerprint,
				*Item.ParentInstancePath,
				*Item.ParentNodeProperty,
				*Item.LayerInterface,
				*Item.LayerName,
				Item.InstanceOrdinalWithinClass);
		}
		return HashUtf8Blake3(Canonical);
	}

	/** Convert a compiler AllocatedNodeIndex into its reversed AnimNodeProperties[] array index. */
	inline int32 AllocatedIndexToPropertyArrayPos(int32 AllocatedNodeIndex, int32 AnimNodePropertyCount)
	{
		if (AllocatedNodeIndex < 0 || AnimNodePropertyCount <= 0)
		{
			return INDEX_NONE;
		}
		const int32 Pos = AnimNodePropertyCount - 1 - AllocatedNodeIndex;
		return (Pos >= 0 && Pos < AnimNodePropertyCount) ? Pos : INDEX_NONE;
	}

	/** Convert an AnimNodeProperties[] array index back to compiler AllocatedNodeIndex. */
	inline int32 PropertyArrayPosToAllocatedIndex(int32 PropertyArrayPos, int32 AnimNodePropertyCount)
	{
		if (PropertyArrayPos < 0 || PropertyArrayPos >= AnimNodePropertyCount)
		{
			return INDEX_NONE;
		}
		return AnimNodePropertyCount - 1 - PropertyArrayPos;
	}

	struct FBindingStalenessCheckInput
	{
		bool bCompileInProgress = false;
		FString ExpectedAttachmentSignature;
		FString ActualAttachmentSignature;
		int64 ExpectedAttachmentEpoch = -1;
		uint64 ActualAttachmentEpoch = 0;
		FString ExpectedClassLayoutFingerprint;
		FString ActualClassLayoutFingerprint;
		int64 ExpectedCompileGeneration = -1;
		uint64 ActualCompileGeneration = 0;
	};

	struct FBindingStalenessCheckResult
	{
		bool bStale = false;
		FString PrimaryReason;
		TArray<FString> Reasons;
	};

	inline FBindingStalenessCheckResult EvaluateBindingStaleness(const FBindingStalenessCheckInput& Input)
	{
		FBindingStalenessCheckResult Out;
		if (Input.bCompileInProgress)
		{
			Out.Reasons.Add(TEXT("compile_in_progress"));
		}
		if (!Input.ExpectedAttachmentSignature.IsEmpty() && Input.ExpectedAttachmentSignature != Input.ActualAttachmentSignature)
		{
			Out.Reasons.Add(TEXT("attachment_signature_changed"));
		}
		if (Input.ExpectedAttachmentEpoch >= 0 && static_cast<uint64>(Input.ExpectedAttachmentEpoch) != Input.ActualAttachmentEpoch)
		{
			Out.Reasons.Add(TEXT("attachment_epoch_changed"));
		}
		if (!Input.ExpectedClassLayoutFingerprint.IsEmpty() && Input.ExpectedClassLayoutFingerprint != Input.ActualClassLayoutFingerprint)
		{
			Out.Reasons.Add(TEXT("class_layout_fingerprint_changed"));
		}
		if (Input.ExpectedCompileGeneration >= 0 && static_cast<uint64>(Input.ExpectedCompileGeneration) != Input.ActualCompileGeneration)
		{
			Out.Reasons.Add(TEXT("compile_generation_changed"));
		}
		Out.bStale = !Out.Reasons.IsEmpty();
		if (Out.bStale)
		{
			Out.PrimaryReason = Out.Reasons[0];
		}
		return Out;
	}
}
