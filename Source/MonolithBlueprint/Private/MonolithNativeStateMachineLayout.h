#pragma once
#include "CoreMinimal.h"
#include "MonolithToolRegistry.h"

class UBlueprint;
class UEdGraph;

namespace MonolithNativeStateMachineLayout
{
FMonolithActionResult Handle(UBlueprint* Blueprint,UEdGraph* Graph,const TSharedPtr<FJsonObject>& Params,bool DryRun);
}
