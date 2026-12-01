#include "MonolithAnimationImportLibrary.h"
#include "Animation/Skeleton.h"
#include "Animation/AnimSequence.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"
#include "Rendering/SkeletalMeshModel.h"

bool UMonolithAnimationImportLibrary::UseLegacyFbxImporter()
{
    IConsoleVariable* Fbx = IConsoleManager::Get().FindConsoleVariable(TEXT("Interchange.FeatureFlags.Import.FBX"));
    IConsoleVariable* Level = IConsoleManager::Get().FindConsoleVariable(TEXT("Interchange.FeatureFlags.Import.FBX.ToLevel"));
    if (!Fbx || !Level) return false;
    Fbx->Set(false, ECVF_SetByCode);
    Level->Set(false, ECVF_SetByCode);
    return !Fbx->GetBool() && !Level->GetBool();
}
int32 UMonolithAnimationImportLibrary::GetSkeletalMeshLod0VertexCount(const USkeletalMesh* Mesh)
{
    const FSkeletalMeshModel* Model = Mesh ? Mesh->GetImportedModel() : nullptr;
    return Model && !Model->LODModels.IsEmpty() ? Model->LODModels[0].NumVertices : INDEX_NONE;
}
int32 UMonolithAnimationImportLibrary::GetSkeletalMeshLod0TriangleCount(const USkeletalMesh* Mesh)
{
    const FSkeletalMeshModel* Model = Mesh ? Mesh->GetImportedModel() : nullptr;
    return Model && !Model->LODModels.IsEmpty() ? Model->LODModels[0].IndexBuffer.Num() / 3 : INDEX_NONE;
}
bool UMonolithAnimationImportLibrary::HasNamedVirtualBone(const USkeleton* Skeleton, FName Name, FName Source, FName Target)
{
    if (!Skeleton) return false;
    for (const FVirtualBone& Bone : Skeleton->GetVirtualBones())
        if (Bone.VirtualBoneName == Name && Bone.SourceBoneName == Source && Bone.TargetBoneName == Target) return true;
    return false;
}
bool UMonolithAnimationImportLibrary::AddNamedVirtualBone(USkeleton* Skeleton, FName Source, FName Target, FName Name)
{
    if (!Skeleton || Name.IsNone() || Source.IsNone() || Target.IsNone()) return false;
    if (HasNamedVirtualBone(Skeleton, Name, Source, Target)) return true;
    if (Skeleton->GetReferenceSkeleton().FindBoneIndex(Name) != INDEX_NONE) return false;
    for (const FVirtualBone& Bone : Skeleton->GetVirtualBones())
        if (Bone.VirtualBoneName == Name) return false;
    return Skeleton->AddNewNamedVirtualBone(Source, Target, Name);
}

#include "PhysicsEngine/PhysicsAsset.h"
bool UMonolithAnimationImportLibrary::SetPhysicsBodyCollisionEnabled(UPhysicsAsset* Asset, int32 BodyA, int32 BodyB, bool bEnabled)
{
    if (!Asset || BodyA == BodyB || !Asset->SkeletalBodySetups.IsValidIndex(BodyA) || !Asset->SkeletalBodySetups.IsValidIndex(BodyB)) return false;
    if (bEnabled) Asset->EnableCollision(BodyA, BodyB);
    else Asset->DisableCollision(BodyA, BodyB);
    return true;
}
bool UMonolithAnimationImportLibrary::RefreshPhysicsAssetBodyIndex(UPhysicsAsset* Asset)
{
    if (!Asset) return false;
    Asset->UpdateBodySetupIndexMap();
    return true;
}
TArray<FIntVector> UMonolithAnimationImportLibrary::GetPhysicsCollisionTableEntries(const UPhysicsAsset* Asset)
{
    TArray<FIntVector> Entries;
    if (!Asset) return Entries;
    for (const auto& Entry : Asset->CollisionDisableTable)
        Entries.Emplace(Entry.Key.Indices[0], Entry.Key.Indices[1], Entry.Value ? 1 : 0);
    Entries.Sort([](const FIntVector& A, const FIntVector& B) { return A.X != B.X ? A.X < B.X : A.Y < B.Y; });
    return Entries;
}
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
UPhysicsAsset* UMonolithAnimationImportLibrary::CreateEmptyPhysicsAsset(const FString& PackagePath)
{
    if (!PackagePath.StartsWith(TEXT("/Game/")) || !FPackageName::IsValidLongPackageName(PackagePath)
        || FPackageName::DoesPackageExist(PackagePath) || FindPackage(nullptr, *PackagePath)) return nullptr;
    UPackage* Package = CreatePackage(*PackagePath);
    if (!Package) return nullptr;
    UPhysicsAsset* Asset = NewObject<UPhysicsAsset>(Package, *FPackageName::GetLongPackageAssetName(PackagePath), RF_Public | RF_Standalone | RF_Transactional);
    if (Asset) { FAssetRegistryModule::AssetCreated(Asset); Package->MarkPackageDirty(); }
    return Asset;
}

bool UMonolithAnimationImportLibrary::FinalizeSequenceSourceModel(UAnimSequence* Sequence)
{
    if (!Sequence || !Sequence->GetDataModelInterface()) return false;
    Sequence->GetController().NotifyPopulated();
    return true;
}

#include "Animation/AnimCompressionTypes.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonSerializer.h"

FString UMonolithAnimationImportLibrary::PrepareSequenceCompressedReadback(UAnimSequence* Sequence)
{
    if (!Sequence) return TEXT("{\"valid_sequence\":false}");
    // The public supported path reuses valid DDC or synchronously finishes the
    // selected sequence (and its declared base). Do not clear or mutate RAW.
    Sequence->CacheDerivedDataForCurrentPlatform();
    TSharedRef<FJsonObject> State = MakeShared<FJsonObject>();
    State->SetBoolField(TEXT("valid_sequence"), true);
    State->SetBoolField(TEXT("synchronous_cache_complete"), true);
    State->SetBoolField(TEXT("compressed_data_valid"), Sequence->IsCompressedDataValid());
    State->SetBoolField(TEXT("bone_compressed_data_valid"), Sequence->IsBoneCompressedDataValid());
    State->SetBoolField(TEXT("curve_compressed_data_valid"), Sequence->IsCurveCompressedDataValid());
    const IConsoleVariable* ForceRaw = IConsoleManager::Get().FindConsoleVariable(TEXT("a.ForceEvalRawData"));
    State->SetBoolField(TEXT("force_raw_cvar_registered"), ForceRaw != nullptr);
    State->SetBoolField(TEXT("force_raw_cvar"), ForceRaw && ForceRaw->GetInt() == 1);
    State->SetBoolField(TEXT("skeleton_virtual_bone_guid_matches"), Sequence->GetSkeleton() && Sequence->GetSkeletonVirtualBoneGuid() == Sequence->GetSkeleton()->GetVirtualBoneGuid());
    {
        const UAnimSequence::FScopedCompressedAnimSequence Compressed = Sequence->GetCompressedData();
        const FCompressedAnimSequence& Data = Compressed.Get();
        State->SetNumberField(TEXT("compressed_bone_tracks"), Data.CompressedTrackToSkeletonMapTable.Num());
        State->SetNumberField(TEXT("compressed_curve_names"), Data.IndexedCurveNames.Num());
        State->SetNumberField(TEXT("compressed_bone_bytes"), Data.CompressedByteStream.Num());
        State->SetNumberField(TEXT("compressed_curve_bytes"), Data.CompressedCurveByteStream.Num());
        State->SetNumberField(TEXT("compressed_keys"), Data.CompressedDataStructure ? Data.CompressedDataStructure->CompressedNumberOfKeys : 0);
    }
    FString Result;
    FJsonSerializer::Serialize(State, TJsonWriterFactory<>::Create(&Result));
    return Result;
}
