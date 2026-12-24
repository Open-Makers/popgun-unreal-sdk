#include "PopgunSDKModule.h"

#include "Interfaces/IPluginManager.h"
#include "PopgunNativeApi.h"

void FPopgunSDKModule::StartupModule()
{
	FString PluginBaseDir;
	if (TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("PopgunSDK")))
	{
		PluginBaseDir = Plugin->GetBaseDir();
	}
	FPopgunNativeApi::Get().Load(PluginBaseDir);
}

void FPopgunSDKModule::ShutdownModule()
{
	FPopgunNativeApi::Get().Unload();
}

IMPLEMENT_MODULE(FPopgunSDKModule, PopgunSDK)
