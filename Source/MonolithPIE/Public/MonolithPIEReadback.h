#pragma once
#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

/** Bounded, read-only scalar access; dotted paths select leaves within structs. */
namespace MonolithPIEReadback
{
	MONOLITHPIE_API TSharedPtr<FJsonObject> Property(UObject* Object, const FString& Path);
}
