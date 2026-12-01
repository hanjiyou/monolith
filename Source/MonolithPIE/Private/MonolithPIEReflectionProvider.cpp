#include "MonolithPIEReflectionProvider.h"
#include "MonolithPIEReadback.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Components/ActorComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Animation/AnimInstance.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

namespace MonolithPIEReflection
{
bool Names(const TSharedPtr<FJsonObject>& Options, const TCHAR* Name, int32 Max, TArray<FString>& Out)
{
	if (!Options->HasField(Name)) return true;
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (!Options->TryGetArrayField(Name, Values) || !Values || Values->Num() > Max) return false;
	for (const auto& Value : *Values)
	{
		FString Text;
		if (!Value || Value->Type != EJson::String || !Value->TryGetString(Text) || Text.IsEmpty() || Text.Len() > 256) return false;
		Out.Add(Text);
	}
	return true;
}
bool Fields(const TSharedPtr<FJsonObject>& Json, std::initializer_list<const TCHAR*> Allowed)
{
	for (const auto& Field : Json->Values)
	{
		bool Found = false;
		for (const TCHAR* Name : Allowed) if (Field.Key == Name) { Found = true; break; }
		if (!Found) return false;
	}
	return true;
}
UObject* Target(const FMonolithPIEObservationContext& C, const TSharedPtr<FJsonObject>& Probe)
{
	FString Kind; Probe->TryGetStringField(TEXT("target"), Kind);
	UObject* Result = Kind == TEXT("controller") ? static_cast<UObject*>(C.Controller) : static_cast<UObject*>(C.Pawn);
	if (Kind == TEXT("component"))
	{
		FString Name, Class; Probe->TryGetStringField(TEXT("component_name"), Name); Probe->TryGetStringField(TEXT("component_class"), Class);
		Result = nullptr;
		if (C.Pawn) for (UActorComponent* Component : C.Pawn->GetComponents())
		{
			if ((!Name.IsEmpty() && Component->GetName() != Name) || (!Class.IsEmpty() && Component->GetClass()->GetPathName() != Class)) continue;
			if (Result) return nullptr; // No arbitrary first component.
			Result = Component;
		}
	}
	FString ObjectProperty;
	if (Probe->TryGetStringField(TEXT("object_property"), ObjectProperty) && !ObjectProperty.IsEmpty() && Result)
	{
		const auto* Property = FindFProperty<FObjectPropertyBase>(Result->GetClass(), *ObjectProperty);
		Result = Property ? Property->GetObjectPropertyValue_InContainer(Result) : nullptr;
	}
	return IsValid(Result) && !Result->IsTemplate() ? Result : nullptr;
}
TSharedPtr<FJsonObject> Function(UObject* TargetObject, const TSharedPtr<FJsonObject>& Spec)
{
	auto Row = MakeShared<FJsonObject>(); FString Name; Spec->TryGetStringField(TEXT("function"), Name);
	Row->SetStringField(TEXT("function"), Name); Row->SetStringField(TEXT("status"), TEXT("not_available"));
	UFunction* Function = TargetObject->FindFunction(FName(*Name));
	if (!Function || !Function->HasAnyFunctionFlags(FUNC_Const | FUNC_BlueprintPure) || Function->ParmsSize > 4096)
		return Row;
	FProperty* Return = nullptr;
	for (TFieldIterator<FProperty> It(Function); It; ++It)
	{
		if (!It->HasAnyPropertyFlags(CPF_Parm)) continue;
		if (!It->HasAnyPropertyFlags(CPF_ReturnParm) || Return) { Row->SetStringField(TEXT("status"), TEXT("input_or_out_parameters_rejected")); return Row; }
		Return = *It;
	}
	const FStrProperty* StringReturn = CastField<FStrProperty>(Return);
	const FBoolProperty* BoolReturn = CastField<FBoolProperty>(Return);
	if (!StringReturn && !BoolReturn) { Row->SetStringField(TEXT("status"), TEXT("only_string_or_bool_return_getters_supported")); return Row; }
	TArray<FString> Paths; Names(Spec, TEXT("json_paths"), 32, Paths);
	if (StringReturn && Paths.IsEmpty()) { Row->SetStringField(TEXT("status"), TEXT("string_getter_requires_json_paths")); return Row; }
	FStructOnScope Parameters(Function);
	TargetObject->ProcessEvent(Function, Parameters.GetStructMemory());
	if (BoolReturn)
	{
		Row->SetStringField(TEXT("status"), TEXT("available")); Row->SetBoolField(TEXT("value"), BoolReturn->GetPropertyValue_InContainer(Parameters.GetStructMemory())); return Row;
	}
	const FString Text = StringReturn->GetPropertyValue_InContainer(Parameters.GetStructMemory());
	if (Text.Len() > 1024 * 1024) { Row->SetStringField(TEXT("status"), TEXT("getter_result_size_limit")); return Row; }
	TSharedPtr<FJsonObject> Parsed;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Parsed) || !Parsed)
	{
		Row->SetStringField(TEXT("status"), TEXT("invalid_json_return")); return Row;
	}
	auto Selected = MakeShared<FJsonObject>();
	for (const FString& Path : Paths)
	{
		TArray<FString> Segments; Path.ParseIntoArray(Segments, TEXT("."));
		TSharedPtr<FJsonObject> At = Parsed; TSharedPtr<FJsonValue> Value;
		for (int32 I = 0; I < Segments.Num(); ++I)
		{
			Value = At->TryGetField(Segments[I]);
			if (I + 1 < Segments.Num())
			{
				if (!Value || Value->Type != EJson::Object) { Value.Reset(); break; }
				At = Value->AsObject();
			}
		}
		auto Field = MakeShared<FJsonObject>(); Field->SetStringField(TEXT("status"), Value ? TEXT("available") : TEXT("not_available"));
		if (Value) Field->SetField(TEXT("value"), Value);
		Selected->SetObjectField(Path, Field);
	}
	Row->SetStringField(TEXT("status"), TEXT("available")); Row->SetObjectField(TEXT("selected_json_fields"), Selected);
	Row->SetStringField(TEXT("freshness"), TEXT("getter_owned_provenance_required"));
	return Row;
}
}

bool FMonolithPIEReflectionProvider::ValidateOptions(const TSharedPtr<FJsonObject>& Options, FString& Error) const
{
	using namespace MonolithPIEReflection;
	const TArray<TSharedPtr<FJsonValue>>* Probes = nullptr;
	if (!Options || Options->Values.Num() != 1 || !Options->TryGetArrayField(TEXT("probes"), Probes) || Probes->Num() < 1 || Probes->Num() > 16)
		{ Error = TEXT("reflection requires 1..16 probes"); return false; }
	TSet<FString> NamesSeen;
	for (const auto& Value : *Probes)
	{
		if (!Value || Value->Type != EJson::Object) { Error = TEXT("probe must be an object"); return false; }
		const auto Probe = Value->AsObject(); FString Name, TargetKind;
		if (!Fields(Probe, {TEXT("name"),TEXT("target"),TEXT("component_name"),TEXT("component_class"),TEXT("object_property"),TEXT("properties"),TEXT("functions")}))
			{ Error = TEXT("unknown reflection probe field"); return false; }
		if (!Probe->TryGetStringField(TEXT("name"), Name) || Name.IsEmpty() || Name.Len() > 64 || NamesSeen.Contains(Name) ||
			!Probe->TryGetStringField(TEXT("target"), TargetKind) || (TargetKind != TEXT("pawn") && TargetKind != TEXT("controller") && TargetKind != TEXT("component")))
			{ Error = TEXT("probe requires unique name and pawn/controller/component target"); return false; }
		NamesSeen.Add(Name);
		FString ComponentName, ComponentClass;
		Probe->TryGetStringField(TEXT("component_name"), ComponentName); Probe->TryGetStringField(TEXT("component_class"), ComponentClass);
		for (const TCHAR* Field : {TEXT("component_name"),TEXT("component_class"),TEXT("object_property")})
		{
			FString Selector;
			if (Probe->HasField(Field) && (!Probe->TryGetStringField(Field, Selector) || Selector.IsEmpty() || Selector.Len() > 256)) { Error = TEXT("invalid reflection object selector"); return false; }
		}
		if (TargetKind == TEXT("component") && ComponentName.IsEmpty() && ComponentClass.IsEmpty()) { Error = TEXT("component probe requires an exact name or class"); return false; }
		TArray<FString> Properties; if (!Names(Probe, TEXT("properties"), 32, Properties)) { Error = TEXT("invalid property paths"); return false; }
		const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
		if (Probe->HasField(TEXT("functions")))
		{
			if (!Probe->TryGetArrayField(TEXT("functions"), Functions) || Functions->Num() > 8) { Error = TEXT("invalid getter list"); return false; }
			for (const auto& Entry : *Functions)
			{
				if (!Entry || Entry->Type != EJson::Object) { Error = TEXT("getter must be an object"); return false; }
				FString FunctionName; TArray<FString> Paths;
				if (!Fields(Entry->AsObject(), {TEXT("function"),TEXT("json_paths")})) { Error = TEXT("unknown getter field"); return false; }
				if (!Entry->AsObject()->TryGetStringField(TEXT("function"), FunctionName) || FunctionName.IsEmpty() || FunctionName.Len() > 128 || !Names(Entry->AsObject(), TEXT("json_paths"), 32, Paths))
					{ Error = TEXT("getter requires function and optional bounded json_paths"); return false; }
			}
		}
	}
	return true;
}

TSharedPtr<FJsonObject> FMonolithPIEReflectionProvider::Observe(const FMonolithPIEObservationContext& Context)
{
	using namespace MonolithPIEReflection;
	auto Out = MakeShared<FJsonObject>(); Out->SetStringField(TEXT("status"), TEXT("available"));
	Out->SetStringField(TEXT("read_phase"), Context.ReadPhase); Out->SetStringField(TEXT("engine_frame"), LexToString(Context.EngineFrame));
	const auto& Probes = Context.Options->GetArrayField(TEXT("probes")); TArray<TSharedPtr<FJsonValue>> Rows;
	for (const auto& Value : Probes)
	{
		const auto Spec = Value->AsObject(); auto Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("name"), Spec->GetStringField(TEXT("name")));
		UObject* Object = Target(Context, Spec);
		Row->SetStringField(TEXT("status"), Object ? TEXT("available") : TEXT("target_missing_or_ambiguous"));
		if (const auto* Anim = Cast<UAnimInstance>(Object))
		{
			if (Anim->IsRunningParallelEvaluation() || (Anim->GetSkelMeshComponent() && Anim->GetSkelMeshComponent()->IsRunningParallelEvaluation()))
			{
				Row->SetStringField(TEXT("status"), TEXT("parallel_animation_read_skipped")); Object = nullptr;
			}
		}
		if (Object)
		{
			Row->SetStringField(TEXT("object_path"), Object->GetPathName());
			TArray<FString> Paths; Names(Spec, TEXT("properties"), 32, Paths); TArray<TSharedPtr<FJsonValue>> Properties, Functions;
			for (const auto& Path : Paths) Properties.Add(MakeShared<FJsonValueObject>(MonolithPIEReadback::Property(Object, Path)));
			const TArray<TSharedPtr<FJsonValue>>* Calls = nullptr;
			if (Spec->TryGetArrayField(TEXT("functions"), Calls)) for (const auto& Call : *Calls) Functions.Add(MakeShared<FJsonValueObject>(Function(Object, Call->AsObject())));
			Row->SetArrayField(TEXT("properties"), Properties); Row->SetArrayField(TEXT("getters"), Functions);
		}
		Rows.Add(MakeShared<FJsonValueObject>(Row));
	}
	Out->SetArrayField(TEXT("probes"), Rows);
	return Out;
}
