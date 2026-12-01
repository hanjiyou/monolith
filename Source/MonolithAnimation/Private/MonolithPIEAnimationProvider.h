#pragma once
#include "MonolithPIEObservationProvider.h"

class FMonolithPIEAnimationProvider final : public IMonolithPIEObservationProvider
{
public:
	virtual FName GetProviderName() const override { return TEXT("runtime_animation"); }
	virtual FString GetSchemaVersion() const override { return TEXT("monolith.pie.animation.v1"); }
	virtual bool ValidateOptions(const TSharedPtr<FJsonObject>& Options, FString& Error) const override;
	virtual TSharedPtr<FJsonObject> Observe(const FMonolithPIEObservationContext& Context) override;
};

namespace MonolithPIEAnimationProvider
{
	void Register();
	void Unregister();
}
