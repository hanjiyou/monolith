#pragma once

#include "CoreMinimal.h"
#include "MonolithPIEObservationProvider.h"

/**
 * Shared Monolith IMonolithPIEObservationProvider registered via IModularFeatures ("adaptive_animation").
 * Provides exact main/linked/postprocess instance selection, change-driven compile/layout/attachment
 * staleness rejection, per-instance targeted sampling, and self-bounded TCHAR output
 * without forcing animation graph evaluation.
 */
class FMonolithPIEAdaptiveAnimationProvider final : public IMonolithPIEObservationProvider
{
public:
	virtual FName GetProviderName() const override;
	virtual FString GetSchemaVersion() const override;
	virtual bool ValidateOptions(const TSharedPtr<FJsonObject>& Options, FString& Error) const override;
	virtual TSharedPtr<FJsonObject> Observe(const FMonolithPIEObservationContext& Context) override;

	static void Register();
	static void Unregister();
};
