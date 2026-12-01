#include "MonolithPIEReadback.h"
#include "MonolithStructFieldResolver.h"
#include "UObject/UnrealType.h"

TSharedPtr<FJsonObject> MonolithPIEReadback::Property(UObject* Target, const FString& Path)
{
	auto Row = MakeShared<FJsonObject>(); Row->SetStringField(TEXT("path"), Path);
	Row->SetStringField(TEXT("status"), TEXT("not_available"));
	if (!IsInGameThread() || !IsValid(Target) || Path.Len() > 256) return Row;
	const auto Found = MonolithStructField::Resolve(Target, Path);
	if (!Found.Leaf || !Found.ValuePtr) return Row;
	const FProperty* Leaf = Found.Leaf; const void* Value = Found.ValuePtr;
	Row->SetStringField(TEXT("type"), Leaf->GetCPPType());
	TSharedPtr<FJsonValue> Json;
	if (const auto* BoolProperty = CastField<FBoolProperty>(Leaf)) Json = MakeShared<FJsonValueBoolean>(BoolProperty->GetPropertyValue(Value));
	else if (const auto* NumberProperty = CastField<FNumericProperty>(Leaf))
	{
		if (NumberProperty->IsFloatingPoint())
		{
			const double Number = NumberProperty->GetFloatingPointPropertyValue(Value);
			if (FMath::IsFinite(Number)) Json = MakeShared<FJsonValueNumber>(Number);
		}
		else
		{
			FString Exact; Leaf->ExportTextItem_Direct(Exact, Value, nullptr, Target, PPF_None);
			Json = MakeShared<FJsonValueString>(Exact); // Preserve integer precision, including uint64.
		}
	}
	else if (const auto* ObjectProperty = CastField<FObjectPropertyBase>(Leaf))
	{
		const UObject* ObjectValue = ObjectProperty->GetObjectPropertyValue(Value);
		if (ObjectValue) Json = MakeShared<FJsonValueString>(ObjectValue->GetPathName());
		else Json = MakeShared<FJsonValueNull>();
	}
	else if (const auto* StringProperty = CastField<FStrProperty>(Leaf))
	{
		const FString& Text = StringProperty->GetPropertyValue(Value);
		if (Text.Len() <= 4096) Json = MakeShared<FJsonValueString>(Text);
		else Row->SetStringField(TEXT("status"), TEXT("value_size_limit"));
	}
	else if (CastField<FNameProperty>(Leaf) || CastField<FTextProperty>(Leaf) || CastField<FEnumProperty>(Leaf))
	{
		FString Text; Leaf->ExportTextItem_Direct(Text, Value, nullptr, Target, PPF_None);
		if (Text.Len() <= 4096) Json = MakeShared<FJsonValueString>(Text);
		else Row->SetStringField(TEXT("status"), TEXT("value_size_limit"));
	}
	else if (CastField<FStructProperty>(Leaf)) Row->SetStringField(TEXT("status"), TEXT("struct_requires_explicit_leaf_path"));
	if (Json.IsValid()) { Row->SetStringField(TEXT("status"), TEXT("available")); Row->SetField(TEXT("value"), Json); }
	return Row;
}
