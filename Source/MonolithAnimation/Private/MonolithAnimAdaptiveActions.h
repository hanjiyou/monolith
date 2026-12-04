#pragma once

#include "CoreMinimal.h"
#include "MonolithToolRegistry.h"

class FMonolithAnimAdaptiveActions
{
public:
	static void RegisterActions(FMonolithToolRegistry& Registry);

private:
	static FMonolithActionResult HandleCapabilities(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult HandleGetCompiledMapping(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult HandleListPIEAnimInstances(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult HandleBuildSamplingPlan(const TSharedPtr<FJsonObject>& Params);
};
