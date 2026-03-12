#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"

class FKiProStereoIngestDeviceModule : public IModuleInterface
{
public:
	void StartupModule() override {}
	void ShutdownModule() override {}
};

IMPLEMENT_MODULE(FKiProStereoIngestDeviceModule, KiProStereoIngestDevice)
