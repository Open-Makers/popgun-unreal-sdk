#pragma once

#include "Modules/ModuleManager.h"

class FPopgunSDKModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
};
