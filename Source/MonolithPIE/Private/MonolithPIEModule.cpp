#include "MonolithPIEActions.h"
#include "Modules/ModuleManager.h"
#include "MonolithSettings.h"

class FMonolithPIEModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		if (GetDefault<UMonolithSettings>()->bEnableEditor) FMonolithPIEActions::Startup();
	}
	virtual void ShutdownModule() override { FMonolithPIEActions::Shutdown(); }
};

IMPLEMENT_MODULE(FMonolithPIEModule, MonolithPIE)
