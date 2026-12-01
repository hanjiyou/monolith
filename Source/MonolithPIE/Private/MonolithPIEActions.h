#pragma once
#include "MonolithToolRegistry.h"

class FMonolithPIEActions
{
public:
	static void Startup();
	static void Shutdown();
	static FMonolithActionResult Capabilities(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult ListTargets(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult Open(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult Run(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult Poll(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult Cancel(const TSharedPtr<FJsonObject>& Params);
	static FMonolithActionResult Close(const TSharedPtr<FJsonObject>& Params);
};
