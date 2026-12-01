#pragma once
#include "MonolithPIEObservationProvider.h"

class FMonolithPIEReflectionProvider final : public IMonolithPIEObservationProvider
{
public:
	virtual FName GetProviderName() const override { return TEXT("reflection"); }
	virtual FString GetSchemaVersion() const override { return TEXT("monolith.pie.reflection.v1"); }
	virtual bool ValidateOptions(const TSharedPtr<FJsonObject>& Options, FString& Error) const override;
	virtual TSharedPtr<FJsonObject> Observe(const FMonolithPIEObservationContext& Context) override;
};
