#pragma once
#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "MonolithAnimationImportLibrary.generated.h"
class USkeleton;
class USkeletalMesh;
class UPhysicsAsset;
class UAnimSequence;

/** Generic editor import capabilities; source ownership and policy belong to the caller. */
UCLASS()
class MONOLITHANIMATION_API UMonolithAnimationImportLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()
public:
    UFUNCTION(BlueprintCallable, Category="Monolith|Animation Import")
    static bool UseLegacyFbxImporter();
    /** Synchronize source-model sampling through the engine's standard Populated notification. */
    UFUNCTION(BlueprintCallable, Category="Monolith|Animation Import")
    static bool FinalizeSequenceSourceModel(UAnimSequence* Sequence);
    /** Synchronize only this sequence's current-platform DDC and report actual compression readiness. Never edits source data. */
    UFUNCTION(BlueprintCallable, Category="Monolith|Animation Import")
    static FString PrepareSequenceCompressedReadback(UAnimSequence* Sequence);
    /** Create a new empty PhysicsAsset without auto-generated bodies or preview UI. Never replaces. */
    UFUNCTION(BlueprintCallable, Category="Monolith|Animation Import")
    static UPhysicsAsset* CreateEmptyPhysicsAsset(const FString& PackagePath);
    UFUNCTION(BlueprintPure, Category="Monolith|Animation Import")
    static int32 GetSkeletalMeshLod0VertexCount(const USkeletalMesh* SkeletalMesh);
    UFUNCTION(BlueprintPure, Category="Monolith|Animation Import")
    static int32 GetSkeletalMeshLod0TriangleCount(const USkeletalMesh* SkeletalMesh);
    UFUNCTION(BlueprintPure, Category="Monolith|Animation Import")
    static bool HasNamedVirtualBone(const USkeleton* Skeleton, FName VirtualBoneName, FName SourceBoneName, FName TargetBoneName);
    UFUNCTION(BlueprintCallable, Category="Monolith|Animation Import")
    static bool AddNamedVirtualBone(USkeleton* Skeleton, FName SourceBoneName, FName TargetBoneName, FName VirtualBoneName);
    UFUNCTION(BlueprintCallable, Category="Monolith|Animation Import")
    static bool SetPhysicsBodyCollisionEnabled(UPhysicsAsset* Asset, int32 BodyA, int32 BodyB, bool bEnabled);
    UFUNCTION(BlueprintCallable, Category="Monolith|Animation Import")
    static bool RefreshPhysicsAssetBodyIndex(UPhysicsAsset* Asset);
    /** Sorted (body A, body B, serialized boolean value) entries, including invalid indices for auditing. */
    UFUNCTION(BlueprintPure, Category="Monolith|Animation Import")
    static TArray<FIntVector> GetPhysicsCollisionTableEntries(const UPhysicsAsset* Asset);
};
