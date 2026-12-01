#pragma once

#include "CoreMinimal.h"

/** Coordination with older Monolith PIE mutators. This is not an OS input lock. */
class MONOLITHPIE_API FMonolithPIEService
{
public:
	static bool HasActiveSessions();
	static bool HasActiveInputLease();
	/** A legacy subsystem reports outstanding holds/smoke sessions before a managed lease is acquired. */
	static void RegisterExternalActivity(FName Name, TFunction<bool()> IsBusy);
	static void UnregisterExternalActivity(FName Name);
};
