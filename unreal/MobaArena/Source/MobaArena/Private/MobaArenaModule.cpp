#include "MobaArenaModule.h"

DEFINE_LOG_CATEGORY(LogMobaArena);

void FMobaArenaModule::StartupModule()
{
	FDefaultGameModuleImpl::StartupModule();
}

void FMobaArenaModule::ShutdownModule()
{
	FDefaultGameModuleImpl::ShutdownModule();
}

IMPLEMENT_PRIMARY_GAME_MODULE(FMobaArenaModule, MobaArena, "MobaArena");
