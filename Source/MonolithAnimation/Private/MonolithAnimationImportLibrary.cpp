#include "MonolithAnimationImportLibrary.h"
#include "Animation/Skeleton.h"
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
