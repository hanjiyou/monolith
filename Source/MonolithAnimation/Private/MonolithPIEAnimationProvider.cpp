#include "MonolithPIEAnimationProvider.h"
#include "MonolithPIEReadback.h"
#include "Animation/AnimClassInterface.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Animation/AnimNode_RelevantAssetPlayerBase.h"
#include "Animation/AnimNode_StateMachine.h"
#include "Components/SkeletalMeshComponent.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Pawn.h"
#include "UObject/UnrealType.h"

namespace MonolithPIEAnimationProvider
{
FMonolithPIEAnimationProvider Instance;
bool Registered = false;
void Register()
{
	if (!Registered) { IModularFeatures::Get().RegisterModularFeature(IMonolithPIEObservationProvider::FeatureName(), &Instance); Registered = true; }
}
void Unregister()
{
	if (Registered) { IModularFeatures::Get().UnregisterModularFeature(IMonolithPIEObservationProvider::FeatureName(), &Instance); Registered = false; }
}
bool Names(const TSharedPtr<FJsonObject>& O, const TCHAR* Field, int32 Limit, TArray<FString>& Out)
{
	if (!O->HasField(Field)) return true;
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (!O->TryGetArrayField(Field, Values) || Values->Num() > Limit) return false;
	for (const auto& V : *Values)
	{
		FString Name;
		if (!V || V->Type != EJson::String || !V->TryGetString(Name) || Name.IsEmpty() || Name.Len() > 256) return false;
		Out.Add(Name);
	}
	return true;
}
int32 Limit(const TSharedPtr<FJsonObject>& O, const TCHAR* Field, int32 Default)
{
	double Number = Default; O->TryGetNumberField(Field, Number); return static_cast<int32>(Number);
}
void Finite(const TSharedPtr<FJsonObject>& O, const TCHAR* Field, double Number)
{
	if (FMath::IsFinite(Number)) O->SetNumberField(Field, Number);
	else O->SetField(Field, MakeShared<FJsonValueNull>());
}
TSharedPtr<FJsonObject> Vector(const FVector& Value)
{
	auto O = MakeShared<FJsonObject>();
	Finite(O, TEXT("x"), Value.X); Finite(O, TEXT("y"), Value.Y); Finite(O, TEXT("z"), Value.Z);
	return O;
}
TSharedPtr<FJsonObject> InstanceSnapshot(UAnimInstance* Anim, const FMonolithPIEObservationContext& C)
{
	auto Out = MakeShared<FJsonObject>();
	Out->SetStringField(TEXT("instance_path"), Anim->GetPathName()); Out->SetStringField(TEXT("class_path"), Anim->GetClass()->GetPathName());
	Out->SetStringField(TEXT("status"), TEXT("available"));
	Out->SetStringField(TEXT("freshness"), TEXT("latest_completed_cache_not_frame_verified"));
	Out->SetNumberField(TEXT("update_counter"), Anim->GetUpdateCounter().Get());
	TArray<FString> Variables; Names(C.Options, TEXT("variables"), 32, Variables);
	TArray<TSharedPtr<FJsonValue>> VariableRows;
	for (const auto& Name : Variables) VariableRows.Add(MakeShared<FJsonValueObject>(MonolithPIEReadback::Property(Anim, Name)));
	Out->SetArrayField(TEXT("variables"), VariableRows);
	UAnimMontage* Montage = Anim->GetCurrentActiveMontage();
	auto MontageRow = MakeShared<FJsonObject>(); MontageRow->SetStringField(TEXT("status"), Montage ? TEXT("active") : TEXT("none"));
	if (Montage)
	{
		MontageRow->SetStringField(TEXT("asset"), Montage->GetPathName());
		Finite(MontageRow, TEXT("position"), Anim->Montage_GetPosition(Montage)); Finite(MontageRow, TEXT("play_rate"), Anim->Montage_GetPlayRate(Montage));
	}
	Out->SetObjectField(TEXT("current_montage"), MontageRow);
	IAnimClassInterface* Interface = IAnimClassInterface::GetFromClass(Anim->GetClass());
	TArray<TSharedPtr<FJsonValue>> Players, Machines;
	int32 PlayerCount = 0, MachineCount = 0, Scanned = 0;
	bool PlayersTruncated = false, MachinesTruncated = false;
	if (Interface)
	{
		for (const FStructProperty* Property : Interface->GetAnimNodeProperties())
		{
			if (++Scanned > 4096) break;
			if (!Property || !Property->Struct) continue;
			if (Property->Struct->IsChildOf(FAnimNode_AssetPlayerRelevancyBase::StaticStruct()))
			{
				const auto* Player = Property->ContainerPtrToValuePtr<FAnimNode_AssetPlayerRelevancyBase>(Anim);
				const double Weight = Player->GetCachedBlendWeight();
				if (!FMath::IsFinite(Weight) || Weight <= 0.00001) continue;
				++PlayerCount;
				if (Players.Num() >= Limit(C.Options, TEXT("max_players"), 16)) { PlayersTruncated = true; continue; }
				auto Row = MakeShared<FJsonObject>(); Row->SetStringField(TEXT("node_property"), Property->GetName());
				Row->SetStringField(TEXT("node_type"), Property->Struct->GetPathName());
				const UAnimationAsset* Asset = Player->GetAnimAsset(); Row->SetStringField(TEXT("asset"), Asset ? Asset->GetPathName() : TEXT(""));
				Finite(Row, TEXT("cached_blend_weight"), Weight); Finite(Row, TEXT("asset_time"), Player->GetCurrentAssetTime());
				Row->SetBoolField(TEXT("looping"), Player->IsLooping()); Players.Add(MakeShared<FJsonValueObject>(Row));
			}
			if (Property->Struct->IsChildOf(FAnimNode_StateMachine::StaticStruct()))
			{
				++MachineCount;
				if (Machines.Num() >= Limit(C.Options, TEXT("max_machines"), 8)) { MachinesTruncated = true; continue; }
				auto* Machine = Property->ContainerPtrToValuePtr<FAnimNode_StateMachine>(Anim);
				const FBakedAnimationStateMachine* Description = Anim->GetMachineDescription(Interface, Machine);
				auto Row = MakeShared<FJsonObject>(); Row->SetStringField(TEXT("node_property"), Property->GetName());
				Row->SetStringField(TEXT("status"), Description ? TEXT("available") : TEXT("description_unavailable"));
				if (Description)
				{
					Row->SetStringField(TEXT("machine"), Description->MachineName.ToString()); Row->SetNumberField(TEXT("current_state_index"), Machine->GetCurrentState());
					const int32 Current = Machine->GetCurrentState();
					if (!Description->States.IsValidIndex(Current))
					{
						Row->SetStringField(TEXT("status"), TEXT("current_state_uninitialized"));
						Machines.Add(MakeShared<FJsonValueObject>(Row)); continue;
					}
					Row->SetStringField(TEXT("current_state"), Description->States.IsValidIndex(Current) ? Description->States[Current].StateName.ToString() : TEXT(""));
					Finite(Row, TEXT("current_state_elapsed"), Machine->GetCurrentStateElapsedTime());
					TArray<TSharedPtr<FJsonValue>> States;
					Row->SetBoolField(TEXT("state_scan_truncated"), Description->States.Num() > 256);
					for (int32 I = 0; I < FMath::Min(Description->States.Num(), 256); ++I)
					{
						const double Weight = Machine->GetStateWeight(I);
						if (!FMath::IsFinite(Weight) || (Weight <= 0.00001 && I != Current)) continue;
						auto State = MakeShared<FJsonObject>(); State->SetStringField(TEXT("name"), Description->States[I].StateName.ToString()); State->SetNumberField(TEXT("index"), I);
						Finite(State, TEXT("weight"), Weight); States.Add(MakeShared<FJsonValueObject>(State));
						if (States.Num() >= 32) { Row->SetBoolField(TEXT("states_truncated"), true); break; }
					}
					Row->SetArrayField(TEXT("relevant_states"), States);
				}
				Machines.Add(MakeShared<FJsonValueObject>(Row));
			}
		}
	}
	Out->SetStringField(TEXT("graph_status"), Interface ? TEXT("supported_nodes_only") : TEXT("anim_class_interface_unavailable"));
	Out->SetArrayField(TEXT("players"), Players); Out->SetArrayField(TEXT("state_machines"), Machines);
	Out->SetNumberField(TEXT("relevant_player_count"), PlayerCount); Out->SetNumberField(TEXT("machine_count"), MachineCount);
	Out->SetBoolField(TEXT("players_truncated"), PlayersTruncated); Out->SetBoolField(TEXT("machines_truncated"), MachinesTruncated);
	Out->SetBoolField(TEXT("node_scan_truncated"), Scanned > 4096);
	return Out;
}
}

bool FMonolithPIEAnimationProvider::ValidateOptions(const TSharedPtr<FJsonObject>& Options, FString& Error) const
{
	using namespace MonolithPIEAnimationProvider;
	const auto O = Options.IsValid() ? Options : MakeShared<FJsonObject>();
	const TSet<FString> Allowed{TEXT("component_name"), TEXT("include_linked"), TEXT("variables"), TEXT("bones"), TEXT("sockets"), TEXT("max_players"), TEXT("max_machines"), TEXT("max_instances")};
	for (const auto& Entry : O->Values)
		if (!Allowed.Contains(FString(*Entry.Key))) { Error = TEXT("unknown animation option"); return false; }
	TArray<FString> Values;
	if (!Names(O, TEXT("variables"), 32, Values) || !Names(O, TEXT("bones"), 16, Values) || !Names(O, TEXT("sockets"), 16, Values)) { Error = TEXT("invalid animation name lists"); return false; }
	for (const TCHAR* Name : {TEXT("max_players"), TEXT("max_machines"), TEXT("max_instances")})
	{
		if (!O->HasField(Name)) continue;
		const auto V = O->TryGetField(Name); double N;
		if (V->Type != EJson::Number || !V->TryGetNumber(N) || !FMath::IsFinite(N) || N < 1 || N > 32 || FMath::FloorToDouble(N) != N) { Error = TEXT("animation limits must be integers in [1,32]"); return false; }
	}
	if (O->HasField(TEXT("include_linked")) && O->TryGetField(TEXT("include_linked"))->Type != EJson::Boolean) { Error = TEXT("include_linked must be bool"); return false; }
	if (O->HasField(TEXT("component_name")))
	{
		FString Name; if (!O->TryGetStringField(TEXT("component_name"), Name) || Name.Len() > 256) { Error = TEXT("invalid component_name"); return false; }
	}
	return true;
}

TSharedPtr<FJsonObject> FMonolithPIEAnimationProvider::Observe(const FMonolithPIEObservationContext& Context)
{
	using namespace MonolithPIEAnimationProvider;
	auto Out = MakeShared<FJsonObject>(); Out->SetStringField(TEXT("status"), TEXT("available"));
	Out->SetStringField(TEXT("read_phase"), Context.ReadPhase); Out->SetStringField(TEXT("engine_frame"), LexToString(Context.EngineFrame));
	TArray<USkeletalMeshComponent*> Meshes; Context.Pawn->GetComponents(Meshes);
	FString ComponentName; Context.Options->TryGetStringField(TEXT("component_name"), ComponentName);
	TArray<TSharedPtr<FJsonValue>> MeshRows;
	for (USkeletalMeshComponent* Mesh : Meshes)
	{
		if (!ComponentName.IsEmpty() && Mesh->GetName() != ComponentName) continue;
		if (MeshRows.Num() >= 8) { Out->SetBoolField(TEXT("meshes_truncated"), true); break; }
		auto Row = MakeShared<FJsonObject>(); Row->SetStringField(TEXT("component_path"), Mesh->GetPathName());
		if (!Mesh->IsRegistered() || Mesh->IsRunningParallelEvaluation())
		{
			Row->SetStringField(TEXT("status"), TEXT("parallel_evaluation_or_unregistered")); MeshRows.Add(MakeShared<FJsonValueObject>(Row)); continue;
		}
		Row->SetStringField(TEXT("status"), TEXT("available"));
		TArray<UAnimInstance*> Instances;
		if (auto* Main = Mesh->GetAnimInstance()) Instances.Add(Main);
		bool IncludeLinked = true; Context.Options->TryGetBoolField(TEXT("include_linked"), IncludeLinked);
		if (IncludeLinked)
		{
			const USkeletalMeshComponent* ConstMesh = Mesh;
			for (auto* Linked : ConstMesh->GetLinkedAnimInstances()) if (IsValid(Linked)) Instances.AddUnique(Linked);
			if (auto* Post = Mesh->GetPostProcessInstance()) Instances.AddUnique(Post);
		}
		TArray<TSharedPtr<FJsonValue>> InstanceRows;
		for (UAnimInstance* Anim : Instances)
		{
			if (InstanceRows.Num() >= Limit(Context.Options, TEXT("max_instances"), 4)) { Row->SetBoolField(TEXT("instances_truncated"), true); break; }
			if (Anim->IsRunningParallelEvaluation()) continue;
			InstanceRows.Add(MakeShared<FJsonValueObject>(InstanceSnapshot(Anim, Context)));
		}
		Row->SetArrayField(TEXT("instances"), InstanceRows);
		TArray<TSharedPtr<FJsonValue>> Transforms;
		for (const TCHAR* Field : {TEXT("bones"), TEXT("sockets")})
		{
			TArray<FString> NamesToRead; Names(Context.Options, Field, 16, NamesToRead);
			for (const FString& Name : NamesToRead)
			{
				auto Value = MakeShared<FJsonObject>(); Value->SetStringField(TEXT("kind"), Field); Value->SetStringField(TEXT("name"), Name);
				const bool Exists = FString(Field) == TEXT("bones") ? Mesh->GetBoneIndex(FName(*Name)) != INDEX_NONE : Mesh->DoesSocketExist(FName(*Name));
				Value->SetStringField(TEXT("status"), Exists ? TEXT("latest_cached_pose_not_frame_verified") : TEXT("not_available"));
				if (Exists)
				{
					const FTransform Transform = Mesh->GetSocketTransform(FName(*Name), RTS_World);
					Value->SetStringField(TEXT("transform_world"), Transform.ToString());
					Value->SetObjectField(TEXT("location_world"), Vector(Transform.GetLocation()));
					Value->SetObjectField(TEXT("scale"), Vector(Transform.GetScale3D()));
					const FQuat Q = Transform.GetRotation(); auto Rotation = MakeShared<FJsonObject>();
					Finite(Rotation, TEXT("x"), Q.X); Finite(Rotation, TEXT("y"), Q.Y); Finite(Rotation, TEXT("z"), Q.Z); Finite(Rotation, TEXT("w"), Q.W);
					Value->SetObjectField(TEXT("rotation_world_quaternion"), Rotation);
				}
				Transforms.Add(MakeShared<FJsonValueObject>(Value));
			}
		}
		Row->SetArrayField(TEXT("transforms"), Transforms); MeshRows.Add(MakeShared<FJsonValueObject>(Row));
	}
	if (MeshRows.IsEmpty()) Out->SetStringField(TEXT("status"), TEXT("mesh_not_available"));
	Out->SetArrayField(TEXT("meshes"), MeshRows);
	return Out;
}
