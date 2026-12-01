#pragma once

#include "CoreMinimal.h"
#include "Features/IModularFeature.h"

class APlayerController;
class APawn;
class UWorld;
class FJsonObject;

/** Borrowed, game-thread-only objects. A provider must not retain or mutate them. */
struct FMonolithPIEObservationContext
{
	UWorld* World = nullptr;
	APlayerController* Controller = nullptr;
	APawn* Pawn = nullptr;
	uint64 EngineFrame = 0;
	double WorldTime = 0;
	FString ReadPhase;
};

/** Register through IModularFeatures on the game thread; unregister before unloading. */
class MONOLITHPIE_API IMonolithPIEObservationProvider : public IModularFeature
{
public:
	static FName FeatureName() { return TEXT("MonolithPIEObservationProvider"); }
	virtual FName GetProviderName() const = 0;
	virtual FString GetSchemaVersion() const = 0;
	/** Return a value snapshot with an explicit status/freshness. Never evaluate an animation graph. */
	virtual TSharedPtr<FJsonObject> Observe(const FMonolithPIEObservationContext& Context) = 0;
};
